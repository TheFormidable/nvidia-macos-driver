// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// plugin_run.m: the kernels of tools/air-nir/metal through the Metal plugin's own compute path, without installing it.
//
// usage: plugin_run PLUGIN NVK.dylib AIRDIR OUTDIR [TEST...]
//
// PLUGIN is a development build of the plugin (build/build_plugin_dev.sh) in a bundle folder of its own whose MacOS
// folder also holds the installed bundle's air-runtime and translator (read only, by link); NVK.dylib a build of NVK
// (build_nvk.sh's out dir). AIRDIR holds each test's <air>.metallib. The plugin is opened in this process and its
// NVMTLDevice made over the NVAccel service, as the card programs of tools/ do with a selected driver (the system's
// default device is never asked for, so the installed plugin is not loaded); the device opens the NVK named
// (NVMTL_ICD_LIB). Its caches go to OUTDIR (NVMTL_AIRCACHE: the AIR cache, and the shader cache beside it), Mesa's disk
// cache is off, and its log is OUTDIR/driver.log. NVMTL_AIR_NIR in this program's environment picks the road (unset:
// AIR to NIR first; 0: SPIR-V only); PLUGIN_RUN_CACHE=<an earlier OUTDIR> runs with that run's caches instead. A plugin
// from before the road (no _road in its pipeline states) is run as all SPIR-V.
//
// For each test (airrun_tests.h, shared with airrun.c): the library from its metallib, the function (with its
// function-constant values), the pipeline state (the road it took is read from the pipeline state's _road), the
// buffers, textures and samplers the setup makes, one dispatch through a compute encoder (indirect for grid2d_indirect),
// the written textures copied back, and the outputs checked against the CPU's reference. Then the same dispatch 21 more
// times, one after the other in one command buffer and on copies of its buffers in video memory, for its GPU time: the
// plugin's per-dispatch timestamp queries (NVMTL_DISPATCH_TIME, OUTDIR/nvmtl-disptime-<pid>.log). Every command buffer is waited for at most 2 s, and NVRM's four fault counters are
// read around every test: if one rises, or a wait runs out, no more GPU work is done (exit 3).
//
// A test that airrun requires the frontend to refuse passes here when its pipeline took the SPIR-V road (or the plugin
// made no pipeline of it). grid2d_base is not run: Metal has no dispatch base (the plugin sets a base itself, for the
// partial threadgroups of dispatchThreads). PLUGIN_RUN_CORRUPT=1 changes a byte of every output before it is checked:
// each test that dispatches must then fail.
//
// Output: one line per test on stdout, and OUTDIR/results.tsv: test, road (nir, spirv, none), outcome, milliseconds to
// make the library, the function and the pipeline state, the dispatch's GPU time in microseconds (median and max of the
// timed runs) and their count, the first mismatch.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <mach-o/dyld.h>
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>
#include <vulkan/vulkan_core.h>   // the format, view-type and sampler enums the tests name

#include "nvmtl_air_nir_abi.h"

#define TIMED_RUNS 21

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;

/* ---- what airrun_tests.h needs ---------------------------------------------------------------------------------- */

struct buf {
   id<MTLBuffer> b;
   void *map;
   size_t size;
};

struct timg {
   id<MTLTexture> tex;
   struct buf stage;   /* level after level, each with all its layers (or depth slices) */
   VkFormat fmt;
   VkImageViewType vtype;
   uint32_t w, h, d, layers, mips, texel;
   bool storage, depth, is_buffer;
   bool rendered;      /* its texels come from a render pass here (tex_ms_clear): nothing uploaded */
};

struct test;
struct run {
   const struct test *t;
   struct buf slot[NVMTL_AIR_NIR_MAX_BUFFERS];
   struct timg tex[16];
   id<MTLSamplerState> samp[32];
   unsigned threads;
   char why[256];
   /* argument buffers: the buffers, textures and samplers a test reaches only through one are made resident
    * (useResource:usage:) and not bound (ab_addr, ab_tex, ab_samp); enc is the argument encoder ab_enc_begin made */
   uint32_t ab_slots, ab_texs, ab_samps;
   id<MTLArgumentEncoder> enc;
   bool ab_unmade;   /* plan-1: an argument encoder the setup asked for was not made (the argument buffer is unwritten) */
   id<MTLVisibleFunctionTable> vft;   /* round 20: the test's visible function table (vft_fns) */
};

static struct buf
buf_make(size_t size)
{
   struct buf b = { .size = size };
   if (size > (16u << 20)) {
      fprintf(stderr, "plugin_run: a buffer of %zu bytes is over the 16 MB limit\n", size);
      exit(2);
   }
   b.b = [dev newBufferWithLength:size ? size : 16 options:MTLResourceStorageModeShared];
   if (!b.b) {
      fprintf(stderr, "plugin_run: newBufferWithLength:%zu failed\n", size);
      exit(2);
   }
   b.map = b.b.contents;
   memset(b.map, 0, size);
   return b;
}

static void *
slot(struct run *r, unsigned i, size_t bytes)
{
   r->slot[i] = buf_make(bytes);
   return r->slot[i].map;
}

static uint32_t
mip_size(uint32_t v, uint32_t m)
{
   return v >> m ? v >> m : 1;
}

static size_t
tex_level_offset(const struct timg *x, uint32_t m)
{
   size_t off = 0;
   for (uint32_t k = 0; k < m; k++)
      off += (size_t)mip_size(x->w, k) * mip_size(x->h, k) * mip_size(x->d, k) * x->layers * x->texel;
   return off;
}

static void *
tex_at(struct run *r, unsigned i, uint32_t m, uint32_t x, uint32_t y, uint32_t zl)
{
   struct timg *t = &r->tex[i];
   uint32_t w = mip_size(t->w, m), h = mip_size(t->h, m);
   return (uint8_t *)t->stage.map + tex_level_offset(t, m) + (((size_t)zl * h + y) * w + x) * t->texel;
}

static MTLPixelFormat
mtl_format(VkFormat f)
{
   switch (f) {
   case VK_FORMAT_R8G8B8A8_UNORM: return MTLPixelFormatRGBA8Unorm;
   case VK_FORMAT_R8G8B8A8_SRGB: return MTLPixelFormatRGBA8Unorm_sRGB;   /* round 14 */
   case VK_FORMAT_R8_UNORM: return MTLPixelFormatR8Unorm;
   case VK_FORMAT_R16G16B16A16_SFLOAT: return MTLPixelFormatRGBA16Float;
   case VK_FORMAT_R32G32B32A32_SFLOAT: return MTLPixelFormatRGBA32Float;   /* round 20 */
   case VK_FORMAT_R16G16B16A16_UINT: return MTLPixelFormatRGBA16Uint;   /* round 20 */
   case VK_FORMAT_R32_SFLOAT: return MTLPixelFormatR32Float;
   case VK_FORMAT_R32_UINT: return MTLPixelFormatR32Uint;
   case VK_FORMAT_D32_SFLOAT: return MTLPixelFormatDepth32Float;
   default:
      fprintf(stderr, "plugin_run: Vulkan format %d has no Metal format here\n", (int)f);
      exit(2);
   }
}

static void
tex_image(struct run *r, unsigned i, VkImageViewType vt, VkFormat fmt, uint32_t texel, uint32_t w, uint32_t h, uint32_t d,
          uint32_t layers, uint32_t mips, bool storage)
{
   struct timg *t = &r->tex[i];
   memset(t, 0, sizeof *t);
   t->fmt = fmt;
   t->vtype = vt;
   t->w = w;
   t->h = h;
   t->d = d;
   t->layers = layers;
   t->mips = mips;
   t->texel = texel;
   t->storage = storage;
   t->depth = fmt == VK_FORMAT_D32_SFLOAT;
   MTLTextureDescriptor *td = [MTLTextureDescriptor new];
   switch (vt) {
   case VK_IMAGE_VIEW_TYPE_1D: td.textureType = MTLTextureType1D; break;
   case VK_IMAGE_VIEW_TYPE_2D: td.textureType = MTLTextureType2D; break;
   case VK_IMAGE_VIEW_TYPE_2D_ARRAY: td.textureType = MTLTextureType2DArray; td.arrayLength = layers; break;
   case VK_IMAGE_VIEW_TYPE_3D: td.textureType = MTLTextureType3D; td.depth = d; break;
   case VK_IMAGE_VIEW_TYPE_CUBE: td.textureType = MTLTextureTypeCube; break;
   case VK_IMAGE_VIEW_TYPE_CUBE_ARRAY: td.textureType = MTLTextureTypeCubeArray; td.arrayLength = layers / 6; break;   /* round 12 */
   default:
      fprintf(stderr, "plugin_run: view type %d has no Metal texture type here\n", (int)vt);
      exit(2);
   }
   td.pixelFormat = mtl_format(fmt);
   td.width = w;
   td.height = h;
   td.mipmapLevelCount = mips;
   td.usage = MTLTextureUsageShaderRead | (storage ? MTLTextureUsageShaderWrite : 0);
   td.storageMode = MTLStorageModePrivate;
   t->tex = [dev newTextureWithDescriptor:td];
   [td release];
   if (!t->tex) {
      fprintf(stderr, "plugin_run: newTextureWithDescriptor failed (texture %u)\n", i);
      exit(2);
   }
   t->stage = buf_make(tex_level_offset(t, mips));
}

static void *
tex_buffer(struct run *r, unsigned i, VkFormat fmt, uint32_t texel, uint32_t n, bool storage)
{
   struct timg *t = &r->tex[i];
   memset(t, 0, sizeof *t);
   t->fmt = fmt;
   t->texel = texel;
   t->w = n;
   t->h = t->d = t->layers = t->mips = 1;
   t->storage = storage;
   t->is_buffer = true;
   t->stage = buf_make((size_t)n * texel);
   MTLTextureDescriptor *td = [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:mtl_format(fmt) width:n
                                 resourceOptions:MTLResourceStorageModeShared
                                           usage:MTLTextureUsageShaderRead | (storage ? MTLTextureUsageShaderWrite : 0)];
   t->tex = [t->stage.b newTextureWithDescriptor:td offset:0 bytesPerRow:(NSUInteger)n * texel];
   if (!t->tex) {
      fprintf(stderr, "plugin_run: texture buffer %u failed\n", i);
      exit(2);
   }
   return t->stage.map;
}

static MTLSamplerAddressMode
mtl_address(VkSamplerAddressMode a)
{
   switch (a) {
   case VK_SAMPLER_ADDRESS_MODE_REPEAT: return MTLSamplerAddressModeRepeat;
   case VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT: return MTLSamplerAddressModeMirrorRepeat;
   case VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER: return MTLSamplerAddressModeClampToZero;
   default: return MTLSamplerAddressModeClampToEdge;
   }
}

static void
samp_create(struct run *r, unsigned slot_, VkFilter filter, VkSamplerAddressMode address, VkSamplerMipmapMode mip, float max_lod)
{
   MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
   sd.minFilter = sd.magFilter = filter == VK_FILTER_LINEAR ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
   sd.mipFilter = mip == VK_SAMPLER_MIPMAP_MODE_LINEAR ? MTLSamplerMipFilterLinear : MTLSamplerMipFilterNearest;
   sd.sAddressMode = sd.tAddressMode = sd.rAddressMode = mtl_address(address);
   sd.lodMinClamp = 0;
   sd.lodMaxClamp = max_lod;
   sd.normalizedCoordinates = YES;
   r->samp[slot_] = [dev newSamplerStateWithDescriptor:sd];
   [sd release];
}

/* a sampler with pixel coordinates (normalizedCoordinates NO): Metal allows nearest or linear, no mipmaps, and the two
 * clamps */
static void
samp_create_pixel(struct run *r, unsigned slot_, VkFilter filter, VkSamplerAddressMode address)
{
   MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
   sd.minFilter = sd.magFilter = filter == VK_FILTER_LINEAR ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
   sd.mipFilter = MTLSamplerMipFilterNotMipmapped;
   sd.sAddressMode = sd.tAddressMode = sd.rAddressMode = mtl_address(address);
   sd.normalizedCoordinates = NO;
   r->samp[slot_] = [dev newSamplerStateWithDescriptor:sd];
   [sd release];
}

/* a multisampled RGBA8 texture of w x h with every sample cleared to rgba by a render pass (tex_ms) */
static void
tex_ms_clear(struct run *r, unsigned i, uint32_t w, uint32_t h, unsigned samples, const float rgba[4])
{
   struct timg *t = &r->tex[i];
   memset(t, 0, sizeof *t);
   t->fmt = VK_FORMAT_R8G8B8A8_UNORM;
   t->vtype = VK_IMAGE_VIEW_TYPE_2D;
   t->w = w; t->h = h; t->d = t->layers = t->mips = 1; t->texel = 4;
   t->rendered = true;
   MTLTextureDescriptor *td = [MTLTextureDescriptor new];
   td.textureType = MTLTextureType2DMultisample;
   td.pixelFormat = MTLPixelFormatRGBA8Unorm;
   td.width = w;
   td.height = h;
   td.sampleCount = samples;
   td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
   td.storageMode = MTLStorageModePrivate;
   t->tex = [dev newTextureWithDescriptor:td];
   [td release];
   if (!t->tex) {
      fprintf(stderr, "plugin_run: no %u-sample texture here\n", samples);
      exit(2);
   }
   MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
   rp.colorAttachments[0].texture = t->tex;
   rp.colorAttachments[0].loadAction = MTLLoadActionClear;
   rp.colorAttachments[0].storeAction = MTLStoreActionStore;
   rp.colorAttachments[0].clearColor = MTLClearColorMake(rgba[0], rgba[1], rgba[2], rgba[3]);
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   [[cb renderCommandEncoderWithDescriptor:rp] endEncoding];
   [cb commit];
   [cb waitUntilCompleted];
}

/* a Depth32Float multisampled texture of w x h (layers > 1: a multisampled array), each sample of layer l drawn to
 * base[l] + (sample + 1) / 16 by tdm_vs/tdm_fs of AIRDIR/<lib>.metallib, one pass per layer (tex_depth_ms) */
static const char *air_dir;
static void
tex_ms_depth(struct run *r, unsigned i, const char *lib_name, uint32_t w, uint32_t h, unsigned samples, unsigned layers,
             const float *base)
{
   struct timg *t = &r->tex[i];
   memset(t, 0, sizeof *t);
   t->fmt = VK_FORMAT_D32_SFLOAT;
   t->vtype = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
   t->w = w; t->h = h; t->d = t->mips = 1; t->layers = layers; t->texel = 4;
   t->depth = t->rendered = true;
   MTLTextureDescriptor *td = [MTLTextureDescriptor new];
   td.textureType = layers > 1 ? MTLTextureType2DMultisampleArray : MTLTextureType2DMultisample;
   td.pixelFormat = MTLPixelFormatDepth32Float;
   td.width = w;
   td.height = h;
   td.arrayLength = layers;
   td.sampleCount = samples;
   td.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
   td.storageMode = MTLStorageModePrivate;
   t->tex = [dev newTextureWithDescriptor:td];
   [td release];
   char path[2048];
   snprintf(path, sizeof path, "%s/%s.metallib", air_dir, lib_name);
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   id<MTLFunction> vf = [lib newFunctionWithName:@"tdm_vs"], ff = [lib newFunctionWithName:@"tdm_fs"];
   MTLRenderPipelineDescriptor *pd = [MTLRenderPipelineDescriptor new];
   pd.vertexFunction = vf;
   pd.fragmentFunction = ff;
   pd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
   pd.rasterSampleCount = samples;
   id<MTLRenderPipelineState> ps = vf && ff ? [dev newRenderPipelineStateWithDescriptor:pd error:&e] : nil;
   MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
   dd.depthCompareFunction = MTLCompareFunctionAlways;
   dd.depthWriteEnabled = YES;
   id<MTLDepthStencilState> ds = [dev newDepthStencilStateWithDescriptor:dd];
   if (!t->tex || !ps || !ds) {
      fprintf(stderr, "plugin_run: no %u-sample depth texture of %u layer(s) drawn here: %s\n", samples, layers,
              e.localizedDescription.UTF8String ?: "no texture or depth state");
      exit(2);
   }
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   for (unsigned l = 0; l < layers; l++) {
      MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
      rp.depthAttachment.texture = t->tex;
      rp.depthAttachment.slice = l;
      rp.depthAttachment.loadAction = MTLLoadActionClear;
      rp.depthAttachment.storeAction = MTLStoreActionStore;
      rp.depthAttachment.clearDepth = 1.0;
      rp.renderTargetWidth = w;
      rp.renderTargetHeight = h;
      id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
      [re setRenderPipelineState:ps];
      [re setDepthStencilState:ds];
      [re setFragmentBytes:&base[l] length:sizeof base[l] atIndex:0];
      [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
      [re endEncoding];
   }
   [cb commit];
   [cb waitUntilCompleted];
   [ps release]; [ds release]; [dd release]; [pd release]; [vf release]; [ff release]; [lib release];
}

/* ---- argument buffers (PLUGIN_ONLY tests): what Metal writes into one, by hand or through an MTLArgumentEncoder --- */

static id<MTLFunction> cur_fn;   /* the test's function: its argument encoders */

/* buffer slot i's GPU address plus off; slot i is made resident instead of bound */
static uint64_t
ab_addr(struct run *r, unsigned i, uint64_t off)
{
   r->ab_slots |= 1u << i;
   return r->slot[i].b.gpuAddress + off;
}

/* texture i's gpuResourceID; texture i is made resident instead of bound */
static uint64_t
ab_tex(struct run *r, unsigned i)
{
   r->ab_texs |= 1u << i;
   return r->tex[i].tex.gpuResourceID._impl;
}

/* sampler i's gpuResourceID; sampler i is not bound */
static uint64_t
ab_samp(struct run *r, unsigned i)
{
   r->ab_samps |= 1u << i;
   return r->samp[i].gpuResourceID._impl;
}

/* the encoder of the argument buffer at [[buffer(index)]] of the test's function, writing into buffer slot dst at off
 * (nested < 0), or the encoder of the argument buffer its member [[id(nested)]] points at; its encodedLength */
static unsigned
ab_enc_begin(struct run *r, unsigned index, int nested, unsigned dst, size_t off)
{
   id<MTLArgumentEncoder> e = nested < 0 ? [cur_fn newArgumentEncoderWithBufferIndex:index]
                                         : [r->enc newArgumentEncoderForBufferAtIndex:(NSUInteger)nested];
   [r->enc release];
   r->enc = e;
   if (!e) {
      r->ab_unmade = true;
      return 0;
   }
   [e setArgumentBuffer:r->slot[dst].b offset:off];
   return (unsigned)e.encodedLength;
}

static void ab_enc_tex(struct run *r, unsigned id, unsigned i) { r->ab_texs |= 1u << i; [r->enc setTexture:r->tex[i].tex atIndex:id]; }
static void ab_enc_samp(struct run *r, unsigned id, unsigned i) { r->ab_samps |= 1u << i; [r->enc setSamplerState:r->samp[i] atIndex:id]; }
static void ab_enc_buf(struct run *r, unsigned id, unsigned i, size_t off)
{
   r->ab_slots |= 1u << i;
   [r->enc setBuffer:r->slot[i].b offset:off atIndex:id];
}
static void *ab_enc_const(struct run *r, unsigned id) { return [r->enc constantDataAtIndex:id]; }

#include "airrun_tests.h"

/* ---- NVRM's fault counters ------------------------------------------------------------------------------------- */

static const char *const counter_names[] = {
   "debug.nvrm_xid_count", "debug.nvrm_chan_recovered", "debug.nvrm_chan_gave_up", "debug.nvrm_chan_dropped",
};
#define NCOUNTERS 4

static void
read_counters(int64_t *v)
{
   for (unsigned i = 0; i < NCOUNTERS; i++) {
      uint64_t raw = 0;
      size_t len = sizeof raw;
      v[i] = sysctlbyname(counter_names[i], &raw, &len, NULL, 0) ? -1 : len == 4 ? (int64_t)(int32_t)(uint32_t)raw : (int64_t)raw;
   }
}

static void
print_counters(const char *when, const int64_t *v)
{
   printf("counters %s:", when);
   for (unsigned i = 0; i < NCOUNTERS; i++)
      printf(" %s=%lld", counter_names[i] + 6, (long long)v[i]);
   printf("\n");
   fflush(stdout);
}

/* ---- one test ---------------------------------------------------------------------------------------------------- */

static double
ms_since(uint64_t t0)
{
   return (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1e6;
}

/* commit and wait at most 2 s; a wait that runs out, a failed command buffer or a counter that rose ends all GPU work */
static bool
submit(id<MTLCommandBuffer> cb, const char *name, char *why, size_t whylen)
{
   int64_t before[NCOUNTERS], after[NCOUNTERS];
   read_counters(before);
   dispatch_semaphore_t done = dispatch_semaphore_create(0);
   [cb addCompletedHandler:^(id<MTLCommandBuffer> c) {
      (void)c;
      dispatch_semaphore_signal(done);
   }];
   [cb commit];
   const long timed_out = dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC));
   read_counters(after);
   bool rose = false;
   for (unsigned i = 0; i < NCOUNTERS; i++)
      rose |= after[i] != before[i];
   if (timed_out || rose) {
      printf("%-16s STOP     %s; no more GPU work\n", name, timed_out ? "the command buffer did not complete in 2 s" : "a fault counter rose");
      print_counters("before", before);
      print_counters("after", after);
      _exit(3);
   }
   if (cb.status != MTLCommandBufferStatusCompleted) {
      snprintf(why, whylen, "command buffer status %ld: %s", (long)cb.status, cb.error.localizedDescription.UTF8String ?: "?");
      return false;
   }
   return true;
}

static void
encode(id<MTLCommandBuffer> cb, const struct test *t, struct run *r, id<MTLComputePipelineState> ps, id<MTLBuffer> ind,
       id<MTLBuffer> const *bufs)
{
   id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
   [ce setComputePipelineState:ps];
   /* what an argument buffer reaches is made resident, not bound (the argument buffer holds its address) */
   for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++)
      if (r->slot[i].b && ((r->ab_slots >> i) & 1))
         [ce useResource:r->slot[i].b usage:MTLResourceUsageRead | MTLResourceUsageWrite];
      else if (r->slot[i].b)
         [ce setBuffer:bufs && bufs[i] ? bufs[i] : r->slot[i].b offset:0 atIndex:i];
   for (unsigned i = 0; i < 16; i++)
      if (r->tex[i].tex && ((r->ab_texs >> i) & 1))
         [ce useResource:r->tex[i].tex usage:MTLResourceUsageRead | (r->tex[i].storage ? MTLResourceUsageWrite : 0)];
      else if (r->tex[i].tex)
         [ce setTexture:r->tex[i].tex atIndex:i];
   for (unsigned i = 0; i < 32; i++)
      if (r->samp[i] && !((r->ab_samps >> i) & 1))
         [ce setSamplerState:r->samp[i] atIndex:i];
   for (unsigned i = 0; i < 2; i++)
      if (t->tg_len[i])
         [ce setThreadgroupMemoryLength:t->tg_len[i] atIndex:i];
   if (r->vft)
      [ce setVisibleFunctionTable:r->vft atBufferIndex:t->vft_buffer];
   MTLSize tg = MTLSizeMake(t->tg[0], t->tg[1], t->tg[2]);
   if (ind)
      [ce dispatchThreadgroupsWithIndirectBuffer:ind indirectBufferOffset:0 threadsPerThreadgroup:tg];
   else
      [ce dispatchThreadgroups:MTLSizeMake(t->groups[0], t->groups[1], t->groups[2]) threadsPerThreadgroup:tg];
   [ce endEncoding];
}

/* the GPU times of a kernel's dispatches in the plugin's timestamp log, after the first (the checked run) */
static unsigned
gpu_times(const char *log, const char *entry, long skip_lines, double *med, double *max)
{
   FILE *f = fopen(log, "r");
   double v[4 * TIMED_RUNS];
   unsigned n = 0, seen = 0;
   char line[512];
   long at = 0;
   while (f && fgets(line, sizeof line, f)) {
      if (at++ < skip_lines)
         continue;
      char name[160];
      double us;
      const char *g = strstr(line, " gpu_us ");
      if (!g || sscanf(line, "cb %*u d %*u %159s", name) != 1 || strcmp(name, entry) || sscanf(g, " gpu_us %lf", &us) != 1)
         continue;
      if (seen++ == 0)
         continue;
      if (n < sizeof v / sizeof *v)
         v[n++] = us;
   }
   if (f)
      fclose(f);
   *med = *max = 0;
   if (!n)
      return 0;
   for (unsigned i = 1; i < n; i++)
      for (unsigned j = i; j && v[j - 1] > v[j]; j--) {
         double x = v[j];
         v[j] = v[j - 1];
         v[j - 1] = x;
      }
   *med = v[n / 2];
   *max = v[n - 1];
   return n;
}

static long
count_lines(const char *path)
{
   FILE *f = fopen(path, "r");
   long n = 0;
   int c;
   while (f && (c = fgetc(f)) != EOF)
      n += c == '\n';
   if (f)
      fclose(f);
   return n;
}

static const char *air_dir, *out_dir;
static bool corrupt;
static char disptime[1024];
static FILE *tsv;
static Ivar road_ivar;

/* MTL_DEBUG_LAYER=1 (plan-1): the device is wrapped in Metal's MTLDebugDevice as MTLCreateSystemDefaultDevice wraps
 * it, so every object the tests make is the layer's; the plugin's own object behind one (its ivars are read below) is
 * the end of its -baseObject chain */
static id
plugin_object(id o)
{
   while (o && [o respondsToSelector:@selector(baseObject)])
      o = [o performSelector:@selector(baseObject)];
   return o;
}

enum outcome { PASS, FAIL, SKIPPED };

/* round 13: PLUGIN_RUN_NO_SPIRV=1 checks every pipeline on the road: none of its functions' SPIR-V was made (their
 * _spirvLazy still set), so the road was the only translation (the safe start's part a); a function made with the
 * translator, or one whose SPIR-V something asked for (the descriptor retry of a bounds-checked buffer, a variant),
 * fails with that reason */
static const char *
spirv_made(id fn)
{
   fn = plugin_object(fn);
   if (!fn)
      return NULL;
   Ivar lazy = class_getInstanceVariable(object_getClass(fn), "_spirvLazy");
   if (!lazy)
      return "the plugin's function has no _spirvLazy";
   if (!*((const BOOL *)(__bridge void *)fn + ivar_getOffset(lazy)))
      return "its SPIR-V was made: the translator ran for it";
   /* round 20: PLUGIN_RUN_NO_LINK_XL=1 too: a linked function's link was not the translator's (nvmtl_link_refs.h) */
   const char *nl = getenv("PLUGIN_RUN_NO_LINK_XL");
   Ivar linked = class_getInstanceVariable(object_getClass(fn), "_linkedAir");
   if (nl && !strcmp(nl, "1") && linked && *((const BOOL *)(__bridge void *)fn + ivar_getOffset(linked))) {
      Ivar xl = class_getInstanceVariable(object_getClass(fn), "_linkTranslator");
      if (!xl)
         return "the plugin's function has no _linkTranslator: the translator linked it";
      if (*((const BOOL *)(__bridge void *)fn + ivar_getOffset(xl)))
         return "the translator linked it";
   }
   return NULL;
}
/* the function a render pipeline's stage was made from: fn, or for fn deferred to its pipeline's link (_needsLink, no
 * SPIR-V of its own) the pipeline's linked function in ivar (round 13) */
static id
stage_made(id ps, id fn, const char *ivar)
{
   ps = plugin_object(ps);
   fn = plugin_object(fn);
   if (!ps || !fn)
      return fn;
   Ivar nl = class_getInstanceVariable(object_getClass(fn), "_needsLink");
   Ivar sp = class_getInstanceVariable(object_getClass(fn), "_spirv");
   Ivar li = class_getInstanceVariable(object_getClass(ps), ivar);
   if (!nl || !sp || !li || !*((const BOOL *)(__bridge void *)fn + ivar_getOffset(nl)))
      return fn;
   NSData *own = object_getIvar(fn, sp);
   id linked = object_getIvar(ps, li);
   return own.length || !linked ? fn : linked;
}
static bool
no_spirv_all(void)
{
   const char *e = getenv("PLUGIN_RUN_NO_SPIRV");
   return e && !strcmp(e, "1");
}

/* round 22: a mesh pipeline's mesh or object function as newFunctionWithName: gives it (NVMTLObjects.m: deferred to the
 * mesh pipeline, no SPIR-V of its own and none ever made: the plugin lowers its AIR into the kernel and the generated
 * vertex function m2v_mesh_vs, whose own SPIR-V the driver's log names) is not one the translator ran for */
static const char *
spirv_made_stage(id fn, bool mesh)
{
   const char *m = spirv_made(fn);
   fn = plugin_object(fn);
   if (!m || !mesh || !fn)
      return m;
   Ivar sp = class_getInstanceVariable(object_getClass(fn), "_spirv");
   Ivar st = class_getInstanceVariable(object_getClass(fn), "_stage");
   NSData *own = sp ? object_getIvar(fn, sp) : nil;
   NSString *stage = st ? object_getIvar(fn, st) : nil;
   return sp && st && !own.length && ([stage isEqualToString:@"mesh"] || [stage isEqualToString:@"object"]) ? NULL : m;
}

static enum outcome
run_test(const struct test *t)
{ @autoreleasepool {
   char path[2048], why[256] = "";
   const char *name = t->name;
   if (t->flags & GRID_BASE) {
      printf("%-16s SKIPPED  Metal has no dispatch base\n", name);
      fprintf(tsv, "%s\tnone\tSKIPPED\t\t\t\t\t\t0\tMetal has no dispatch base\n", name);
      return SKIPPED;
   }
   if ((t->flags & ROBUST_ONLY) && !(getenv("NVMTL_COMPUTE_ROBUST") && !strcmp(getenv("NVMTL_COMPUTE_ROBUST"), "1"))) {
      printf("%-16s SKIPPED  reads past a buffer's end: only with NVMTL_COMPUTE_ROBUST=1\n", name);
      fprintf(tsv, "%s\tnone\tSKIPPED\t\t\t\t\t\t0\tonly with NVMTL_COMPUTE_ROBUST=1\n", name);
      return SKIPPED;
   }
   snprintf(path, sizeof path, "%s/%s.metallib", air_dir, t->air ? t->air : t->name);
   if (t->air && !strcmp(t->air, "ca_vblur") && access(path, R_OK) != 0) {   /* CoreAnimation's: PLUGIN_RUN_EXTRA_AIR */
      printf("%-16s SKIPPED  no %s.metallib (PLUGIN_RUN_EXTRA_AIR)\n", name, t->air);
      fprintf(tsv, "%s\tnone\tSKIPPED\t\t\t\t\t\t0\tno library\n", name);
      return SKIPPED;
   }
   NSError *e = nil;
   uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   const double lib_ms = ms_since(t0);
   if (!lib) {
      printf("%-16s FAIL     no library from %s: %s\n", name, path, e.localizedDescription.UTF8String ?: "?");
      fprintf(tsv, "%s\tnone\tFAIL\t\t\t\t\t\t0\tno library\n", name);
      return FAIL;
   }
   t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
   id<MTLFunction> fn = nil;
   if (t->fc) {
      MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
      for (unsigned i = 0; i < t->fc->n; i++)   /* the plugin hands over the bytes; only their width follows the type (round 25: 12, an int3) */
         [cv setConstantValue:t->fc->v[i].bytes type:t->fc->v[i].size == 1 ? MTLDataTypeBool : t->fc->v[i].size == 12 ? MTLDataTypeInt3 : MTLDataTypeUInt atIndex:t->fc->v[i].index];
      fn = [lib newFunctionWithName:@(t->entry) constantValues:cv error:&e];
      [cv release];
   } else
      fn = [lib newFunctionWithName:@(t->entry)];
   const double fn_ms = ms_since(t0);
   id<MTLComputePipelineState> ps = nil;
   id<MTLVisibleFunctionTable> vft_made = nil;   /* round 20: vft_fns' table (released with the run) */
   double ps_ms = 0;
   if (fn && t->stage_in == 1) {
      /* round 13: stage_in_k's stage-input layout (airrun_tests.h stage_in_setup) */
      t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      MTLComputePipelineDescriptor *cd = [MTLComputePipelineDescriptor new];
      cd.computeFunction = fn;
      MTLStageInputOutputDescriptor *sd = [MTLStageInputOutputDescriptor stageInputOutputDescriptor];
      const struct { unsigned a, buf, off; MTLAttributeFormat f; } at[] = {
         { 0, 1, 0, MTLAttributeFormatFloat3 }, { 1, 1, 12, MTLAttributeFormatHalf4 }, { 2, 2, 4, MTLAttributeFormatUInt2 },
         { 3, 3, 0, MTLAttributeFormatUChar4Normalized }, { 4, 4, 8, MTLAttributeFormatInt }, { 5, 1, 4, MTLAttributeFormatFloat2 } };
      for (unsigned i = 0; i < 6; i++) {
         sd.attributes[at[i].a].format = at[i].f;
         sd.attributes[at[i].a].bufferIndex = at[i].buf;
         sd.attributes[at[i].a].offset = at[i].off;
      }
      sd.layouts[1].stride = 20; sd.layouts[1].stepFunction = MTLStepFunctionThreadPositionInGridX; sd.layouts[1].stepRate = 1;
      sd.layouts[2].stride = 16; sd.layouts[2].stepFunction = MTLStepFunctionThreadPositionInGridY; sd.layouts[2].stepRate = 2;
      sd.layouts[3].stride = 4; sd.layouts[3].stepFunction = MTLStepFunctionConstant; sd.layouts[3].stepRate = 0;
      sd.layouts[4].stride = 12; sd.layouts[4].stepFunction = MTLStepFunctionThreadPositionInGridX; sd.layouts[4].stepRate = 3;
      cd.stageInputDescriptor = sd;
      ps = [dev newComputePipelineStateWithDescriptor:cd options:MTLPipelineOptionNone reflection:NULL error:&e];
      [cd release];
      ps_ms = ms_since(t0);
   } else if (fn && t->linked_air && t->vft_fns) {
      /* round 20: the table's functions linked to the pipeline (the table itself is made after it, below) */
      snprintf(path, sizeof path, "%s/%s.metallib", air_dir, t->linked_air);
      id<MTLLibrary> llib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
      NSMutableArray *fns = [NSMutableArray array];
      for (NSString *fname in [@(t->vft_fns) componentsSeparatedByString:@","]) {
         id<MTLFunction> f = [llib newFunctionWithName:fname];
         if (f) { [fns addObject:f]; [f release]; }
      }
      if (fns.count == [@(t->vft_fns) componentsSeparatedByString:@","].count) {
         t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
         MTLComputePipelineDescriptor *cd = [MTLComputePipelineDescriptor new];
         cd.computeFunction = fn;
         MTLLinkedFunctions *lf = [MTLLinkedFunctions linkedFunctions];
         lf.functions = fns;
         cd.linkedFunctions = lf;
         ps = [dev newComputePipelineStateWithDescriptor:cd options:MTLPipelineOptionNone reflection:NULL error:&e];
         [cd release];
         ps_ms = ms_since(t0);
         if (ps) {
            MTLVisibleFunctionTableDescriptor *vd = [MTLVisibleFunctionTableDescriptor visibleFunctionTableDescriptor];
            vd.functionCount = strlen(t->vft_slots);
            vft_made = [ps newVisibleFunctionTableWithDescriptor:vd];
            for (size_t k = 0; vft_made && k < strlen(t->vft_slots); k++) {
               id<MTLFunctionHandle> h = [ps functionHandleWithFunction:fns[(NSUInteger)(t->vft_slots[k] - '0')]];
               if (!h) { printf("%-16s note     no function handle for slot %zu\n", name, k); continue; }
               [vft_made setFunction:h atIndex:k];
            }
         }
      } else
         printf("%-16s note     not every function of %s is in %s\n", name, t->vft_fns, path);
      [llib release];
   } else if (fn && t->linked_air) {
      /* round 13: vis_k's linked visible function (the compute descriptor's linkedFunctions) */
      snprintf(path, sizeof path, "%s/%s.metallib", air_dir, t->linked_air);
      id<MTLLibrary> llib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
      id<MTLFunction> lfn = [llib newFunctionWithName:@(t->linked_fn)];
      if (lfn) {
         t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
         MTLComputePipelineDescriptor *cd = [MTLComputePipelineDescriptor new];
         cd.computeFunction = fn;
         MTLLinkedFunctions *lf = [MTLLinkedFunctions linkedFunctions];
         lf.functions = @[ lfn ];
         cd.linkedFunctions = lf;
         ps = [dev newComputePipelineStateWithDescriptor:cd options:MTLPipelineOptionNone reflection:NULL error:&e];
         [cd release];
         ps_ms = ms_since(t0);
      } else
         printf("%-16s note     no linked function %s in %s\n", name, t->linked_fn, path);
      [lfn release]; [llib release];
   } else if (fn) {
      t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      ps = [dev newComputePipelineStateWithFunction:fn error:&e];
      ps_ms = ms_since(t0);
   }
   const int road = ps && road_ivar ? *((const uint8_t *)(__bridge void *)plugin_object(ps) + ivar_getOffset(road_ivar)) : ps ? 0 : -1;
   const char *road_name = road == 1 ? "nir" : road == 0 ? "spirv" : "none";
   if (t->flags & MUST_REFUSE) {
      const bool ok = road != 1;
      printf("%-16s %s road %s (the frontend must refuse it)\n", name, ok ? "PASS    " : "FAIL    ", road_name);
      fprintf(tsv, "%s\t%s\t%s\t%.3f\t%.3f\t%.3f\t\t\t0\t%s\n", name, road_name, ok ? "PASS" : "FAIL", lib_ms, fn_ms, ps_ms,
              ok ? "" : "took the AIR-to-NIR road");
      [ps release]; [fn release]; [lib release];
      return ok ? PASS : FAIL;
   }
   /* with NVMTL_COMPUTE_ROBUST=1 a kernel made with a stage-input layout keeps the SPIR-V road: the frontend refuses it
    * (the translator's module keeps the layout's buffers storage-buffer descriptors then) */
   if (ps && (t->flags & MUST_ROAD) && road != 1 && !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0")) &&
       !(t->stage_in && getenv("NVMTL_COMPUTE_ROBUST") && !strcmp(getenv("NVMTL_COMPUTE_ROBUST"), "1"))) {
      printf("%-16s FAIL     took the SPIR-V road, which it must not with the road on (not dispatched)\n", name);
      fprintf(tsv, "%s\t%s\tFAIL\t%.3f\t%.3f\t%.3f\t\t\t0\ttook the SPIR-V road\n", name, road_name, lib_ms, fn_ms, ps_ms);
      [ps release]; [fn release]; [lib release];
      return FAIL;
   }
   /* round 13: made without the translator, its SPIR-V never made (the frontend's own reflection and kept buffers). Not
    * with NVMTL_COMPUTE_ROBUST=1: a bounds-checked kernel that indexes a buffer by its grid position asks the translator's
    * module which buffers it keeps (the descriptor retry; the frontend decides few of them itself) */
   if (((t->flags & NO_SPIRV) || (no_spirv_all() && road == 1)) && !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0")) &&
       !(getenv("NVMTL_COMPUTE_ROBUST") && !strcmp(getenv("NVMTL_COMPUTE_ROBUST"), "1") && !no_spirv_all())) {
      /* a kernel that calls visible functions: the pipeline's linked function (its _function), the descriptor's own
       * one deferred to the link and never translated */
      id cfn = ps ? stage_made(ps, fn, "_function") : fn;
      cfn = plugin_object(cfn);
      Ivar lazy = cfn ? class_getInstanceVariable(object_getClass(cfn), "_spirvLazy") : NULL;
      const bool none = lazy && *((const BOOL *)(__bridge void *)cfn + ivar_getOffset(lazy));
      const char *made = none ? spirv_made(cfn) : NULL;   /* round 20: with PLUGIN_RUN_NO_LINK_XL=1, the link's maker too */
      if (!ps || !none || made) {
         printf("%-16s FAIL     %s (not dispatched)\n", name, !ps ? "no pipeline" : made ? made :
                lazy ? "its SPIR-V was made: the translator ran for it" : "the plugin's function has no _spirvLazy");
         fprintf(tsv, "%s\t%s\tFAIL\t%.3f\t%.3f\t%.3f\t\t\t0\tthe translator ran\n", name, road_name, lib_ms, fn_ms, ps_ms);
         [ps release]; [fn release]; [lib release];
         return FAIL;
      }
   }
   if (!ps) {
      printf("%-16s FAIL     no pipeline: %s\n", name, e.localizedDescription.UTF8String ?: (fn ? "?" : "no function"));
      fprintf(tsv, "%s\tnone\tFAIL\t%.3f\t%.3f\t%.3f\t\t\t0\tno pipeline\n", name, lib_ms, fn_ms, ps_ms);
      [fn release]; [lib release];
      return FAIL;
   }

   struct run r;
   memset(&r, 0, sizeof r);
   r.t = t;
   r.vft = vft_made;
   r.threads = t->tg[0] * t->tg[1] * t->tg[2] * t->groups[0] * t->groups[1] * t->groups[2];
   rng_state = 0x9e3779b9u ^ (uint32_t)strlen(t->name) * 2654435761u;
   cur_fn = fn;
   t->setup(&r);
   [r.enc release];
   r.enc = nil;
   /* plan-1: a kernel whose argument buffer could not be encoded is not dispatched: it would read the pointers of an
    * unwritten argument buffer (behind Metal's debug layer, which makes no encoder of this plugin's reflection, that
    * was a GPU fault on this process's channel) */
   if (r.ab_unmade) {
      printf("%-16s FAIL     an argument encoder was not made (not dispatched)\n", name);
      fprintf(tsv, "%s\t%s\tFAIL\t%.3f\t%.3f\t%.3f\t\t\t0\tno argument encoder\n", name, road_name, lib_ms, fn_ms, ps_ms);
      for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++)
         [r.slot[i].b release];
      for (unsigned i = 0; i < 16; i++) {
         [r.tex[i].tex release];
         [r.tex[i].stage.b release];
      }
      for (unsigned i = 0; i < 32; i++)
         [r.samp[i] release];
      [r.vft release];
      [ps release]; [fn release]; [lib release];
      return FAIL;
   }
   id<MTLBuffer> ind = nil;
   if (t->flags & GRID_INDIRECT) {
      ind = [dev newBufferWithLength:16 options:MTLResourceStorageModeShared];
      uint32_t *g = ind.contents;
      g[0] = t->groups[0];
      g[1] = t->groups[1];
      g[2] = t->groups[2];
   }

   id<MTLCommandBuffer> cb = [queue commandBuffer];
   bool any = false;
   for (unsigned i = 0; i < 16; i++)
      any |= r.tex[i].tex && !r.tex[i].is_buffer && !r.tex[i].rendered;
   if (any) {   /* uploads: each level and slice from its part of the staging copy */
      id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
      for (unsigned i = 0; i < 16; i++) {
         struct timg *x = &r.tex[i];
         if (!x->tex || x->is_buffer || x->rendered)
            continue;
         const bool is3d = x->vtype == VK_IMAGE_VIEW_TYPE_3D;
         for (uint32_t m = 0; m < x->mips; m++) {
            const uint32_t w = mip_size(x->w, m), h = mip_size(x->h, m), d = is3d ? mip_size(x->d, m) : 1;
            for (uint32_t s = 0; s < (is3d ? 1 : x->layers); s++)
               [be copyFromBuffer:x->stage.b sourceOffset:tex_level_offset(x, m) + (size_t)s * w * h * x->texel
                  sourceBytesPerRow:(NSUInteger)w * x->texel sourceBytesPerImage:(NSUInteger)w * h * x->texel
                         sourceSize:MTLSizeMake(w, h, d) toTexture:x->tex destinationSlice:s destinationLevel:m
                  destinationOrigin:MTLOriginMake(0, 0, 0)];
         }
      }
      [be endEncoding];
   }
   encode(cb, t, &r, ps, ind, NULL);
   any = false;
   for (unsigned i = 0; i < 16; i++)
      any |= r.tex[i].tex && !r.tex[i].is_buffer && r.tex[i].storage;
   if (any) {   /* written textures: copied back into their staging copy */
      id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
      for (unsigned i = 0; i < 16; i++) {
         struct timg *x = &r.tex[i];
         if (!x->tex || x->is_buffer || !x->storage)
            continue;
         const bool is3d = x->vtype == VK_IMAGE_VIEW_TYPE_3D;
         for (uint32_t m = 0; m < x->mips; m++) {
            const uint32_t w = mip_size(x->w, m), h = mip_size(x->h, m), d = is3d ? mip_size(x->d, m) : 1;
            for (uint32_t s = 0; s < (is3d ? 1 : x->layers); s++)
               [be copyFromTexture:x->tex sourceSlice:s sourceLevel:m sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, d)
                          toBuffer:x->stage.b destinationOffset:tex_level_offset(x, m) + (size_t)s * w * h * x->texel
             destinationBytesPerRow:(NSUInteger)w * x->texel destinationBytesPerImage:(NSUInteger)w * h * x->texel];
         }
      }
      [be endEncoding];
   }
   const long skip = count_lines(disptime);
   bool ok = submit(cb, name, why, sizeof why);
   if (ok && corrupt) {
      for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++)
         if (r.slot[i].map)
            ((uint8_t *)r.slot[i].map)[3] ^= 0x40;
      for (unsigned i = 0; i < 16; i++)
         if (r.tex[i].stage.map)
            ((uint8_t *)r.tex[i].stage.map)[3] ^= 0x40;
   }
   if (ok) {
      ok = t->check(&r);
      if (!ok)
         snprintf(why, sizeof why, "%s", r.why);
   }
   /* the GPU time of the same dispatch: TIMED_RUNS more, one after the other in one command buffer, so that the GPU
    * does not idle between them */
   if (!corrupt) {
      @autoreleasepool {
         /* the buffers in video memory, copies of the checked run's: the kernel's time, not system memory's latency */
         id<MTLBuffer> priv[NVMTL_AIR_NIR_MAX_BUFFERS] = { nil };
         id<MTLCommandBuffer> tcb = [queue commandBuffer];
         id<MTLBlitCommandEncoder> be = [tcb blitCommandEncoder];
         for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++) {
            if (!r.slot[i].b)
               continue;
            priv[i] = [dev newBufferWithLength:r.slot[i].b.length options:MTLResourceStorageModePrivate];
            if (priv[i])
               [be copyFromBuffer:r.slot[i].b sourceOffset:0 toBuffer:priv[i] destinationOffset:0 size:r.slot[i].b.length];
         }
         [be endEncoding];
         for (unsigned k = 0; k < TIMED_RUNS; k++)
            encode(tcb, t, &r, ps, ind, priv);
         char w2[256];
         (void)submit(tcb, name, w2, sizeof w2);
         for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++)
            [priv[i] release];
      }
   }
   double med = 0, max = 0;
   const unsigned n = corrupt ? 0 : gpu_times(disptime, t->entry, skip, &med, &max);
   printf("%-16s %s road %-5s library %.2f ms, function %.2f ms, pipeline %.2f ms, GPU %.2f us (max %.2f, %u runs)%s%s\n", name,
          ok ? "PASS    " : "FAIL    ", road_name, lib_ms, fn_ms, ps_ms, med, max, n, ok ? "" : "  ", ok ? "" : why);
   fprintf(tsv, "%s\t%s\t%s\t%.3f\t%.3f\t%.3f\t%.2f\t%.2f\t%u\t%s\n", name, road_name, ok ? "PASS" : "FAIL", lib_ms, fn_ms, ps_ms, med,
           max, n, ok ? "" : why);
   fflush(stdout);
   fflush(tsv);
   for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++)
      [r.slot[i].b release];
   for (unsigned i = 0; i < 16; i++) {
      [r.tex[i].tex release];
      [r.tex[i].stage.b release];
   }
   for (unsigned i = 0; i < 32; i++)
      [r.samp[i] release];
   [ind release];
   [r.vft release];
   [ps release];
   [fn release];
   [lib release];
   return ok ? PASS : FAIL;
} }

/* ---- the align guard (round 4) ------------------------------------------------------------------------------------
 * align_copy's float4 accesses promise 16 bytes. Dispatched once with its buffers at offsets that keep the promise (the
 * kernel's own build runs) and once at offsets 4 and 8 (the plugin's align guard must run the build the frontend made
 * with NVMTL_AIR_NIR_ALIGN4, and say so in the log); both results are checked exactly. */
static bool
align_dispatch(id<MTLComputePipelineState> ps, unsigned off_in, unsigned off_out, unsigned n, char *why, size_t whylen)
{
   id<MTLBuffer> in = [dev newBufferWithLength:16 * n + 32 options:MTLResourceStorageModeShared];
   id<MTLBuffer> out = [dev newBufferWithLength:16 * n + 32 options:MTLResourceStorageModeShared];
   memset(out.contents, 0, 16 * n + 32);
   float *src = (float *)((uint8_t *)in.contents + off_in), *dst = (float *)((uint8_t *)out.contents + off_out);
   for (unsigned k = 0; k < 4 * n; k++)
      src[k] = rndf(-4, 4);
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
   [ce setComputePipelineState:ps];
   [ce setBuffer:in offset:off_in atIndex:0];
   [ce setBuffer:out offset:off_out atIndex:1];
   [ce dispatchThreadgroups:MTLSizeMake(n / 64, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
   [ce endEncoding];
   bool ok = submit(cb, "align_misaligned", why, whylen);
   static const float add[4] = { 1, 2, 3, 4 };
   for (unsigned k = 0; ok && k < 4 * n; k++) {
      const float want = src[k] * 2 + add[k % 4];
      if (dst[k] != want) {
         snprintf(why, whylen, "offsets %u/%u: element %u is %.7g, want %.7g", off_in, off_out, k, dst[k], want);
         ok = false;
      }
   }
   if (ok && corrupt) {
      dst[5] += 1;
      ok = dst[5] == src[5] * 2 + add[1];
      if (!ok)
         snprintf(why, whylen, "offsets %u/%u: element 5 changed (PLUGIN_RUN_CORRUPT)", off_in, off_out);
   }
   [in release];
   [out release];
   return ok;
}

static enum outcome
run_align_test(void)
{ @autoreleasepool {
   const char *name = "align_misaligned";
   char path[2048], why[256] = "";
   if (getenv("NVMTL_COMPUTE_ROBUST") && !strcmp(getenv("NVMTL_COMPUTE_ROBUST"), "1")) {
      /* with buffer robustness the SPIR-V road keeps align_copy's buffers bounds-checked descriptors, which cannot be
       * bound at offset 4 or 8 (NVK's 16-byte storage-buffer alignment: the plugin binds the dummy), and its SAFE build
       * keeps them so (only without robustness does it read every buffer through its address); the road takes the
       * SPIR-V road for this kernel there (a store to a kept buffer) */
      printf("%-16s SKIPPED  with NVMTL_COMPUTE_ROBUST=1 a misaligned binding of a bounds-checked descriptor reads the dummy\n", name);
      fprintf(tsv, "%s\tnone\tSKIPPED\t\t\t\t\t\t0\twith NVMTL_COMPUTE_ROBUST=1\n", name);
      return SKIPPED;
   }
   snprintf(path, sizeof path, "%s/align_guard.metallib", air_dir);
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   id<MTLFunction> fn = [lib newFunctionWithName:@"align_copy"];
   id<MTLComputePipelineState> ps = fn ? [dev newComputePipelineStateWithFunction:fn error:&e] : nil;
   const int road = ps && road_ivar ? *((const uint8_t *)(__bridge void *)plugin_object(ps) + ivar_getOffset(road_ivar)) : ps ? 0 : -1;
   const char *road_name = road == 1 ? "nir" : road == 0 ? "spirv" : "none";
   bool ok = ps != nil;
   if (!ok)
      snprintf(why, sizeof why, "no pipeline: %s", e.localizedDescription.UTF8String ?: "?");
   rng_state = 0x2545f491u;
   char logp[1024];
   snprintf(logp, sizeof logp, "%s/driver.log", out_dir);
   const long before = count_lines(logp);
   if (ok)
      ok = align_dispatch(ps, 0, 0, 256, why, sizeof why);
   const long mid = count_lines(logp);
   if (ok)
      ok = align_dispatch(ps, 4, 8, 256, why, sizeof why);
   /* the guard's line, after the misaligned dispatch only */
   bool guard_aligned = false, guard_misaligned = false;
   FILE *f = fopen(logp, "r");
   char line[1024];
   long at = 0;
   while (f && fgets(line, sizeof line, f)) {
      at++;
      if (at <= before || !strstr(line, "align guard: buffer") || !strstr(line, "SAFE module"))
         continue;
      if (strstr(line, "FAILED"))
         continue;
      if (at <= mid)
         guard_aligned = true;
      else
         guard_misaligned = true;
   }
   if (f)
      fclose(f);
   if (ok && road == 1 && (guard_aligned || !guard_misaligned)) {
      ok = false;
      snprintf(why, sizeof why, "the align guard %s", guard_aligned ? "ran the SAFE build for aligned buffers" : "did not run the SAFE build for the misaligned ones");
   }
   printf("%-16s %s road %-5s aligned and misaligned (4, 8) offsets, ALIGN4 build %s%s%s\n", name, ok ? "PASS    " : "FAIL    ",
          road_name, guard_misaligned ? "ran" : "did not run", ok ? "" : "  ", ok ? "" : why);
   fprintf(tsv, "%s\t%s\t%s\t\t\t\t\t\t0\t%s\n", name, road_name, ok ? "PASS" : "FAIL", ok ? "" : why);
   fflush(tsv);
   [ps release];
   [fn release];
   [lib release];
   return ok ? PASS : FAIL;
} }

/* ---- render pipelines (render_tests.h) ---------------------------------------------------------------------------- */

#include "render_tests.h"

static Ivar rroad_ivar;
static FILE *rtsv;

static double
median(double *v, unsigned n)
{
   for (unsigned i = 1; i < n; i++)
      for (unsigned j = i; j && v[j - 1] > v[j]; j--) {
         double x = v[j];
         v[j] = v[j - 1];
         v[j - 1] = x;
      }
   return n ? v[n / 2] : 0;
}

static id<MTLTexture>
rtarget_layers(MTLPixelFormat f, unsigned layers)
{
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:RW height:RH mipmapped:NO];
   if (layers > 1) {   /* round 19: an amplified pass's layered target */
      td.textureType = MTLTextureType2DArray;
      td.arrayLength = layers;
   }
   td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
   td.storageMode = MTLStorageModePrivate;
   id<MTLTexture> t = [dev newTextureWithDescriptor:td];
   if (!t) {
      fprintf(stderr, "plugin_run: no %ux%u render target of format %lu\n", RW, RH, (unsigned long)f);
      exit(2);
   }
   return t;
}
static id<MTLTexture> rtarget(MTLPixelFormat f) { return rtarget_layers(f, 1); }

static unsigned
rbpp(MTLPixelFormat f)
{
   switch (f) {
   case MTLPixelFormatRGBA32Float: return 16;
   case MTLPixelFormatR8Unorm: case MTLPixelFormatA8Unorm: return 1;
   case MTLPixelFormatRGBA8Unorm: case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatR32Float: case MTLPixelFormatR32Uint:
   case MTLPixelFormatDepth32Float: return 4;
   default: fprintf(stderr, "plugin_run: format %lu has no size here\n", (unsigned long)f); exit(2);
   }
}

/* one pass over the targets with n draws (the first clears them) */
static void
rencode(id<MTLCommandBuffer> cb, const struct rtest *t, struct rrun *r, id<MTLRenderPipelineState> ps, id<MTLDepthStencilState> ds,
        id<MTLTexture> const *col, id<MTLTexture> depth, unsigned n)
{
   MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
   for (unsigned i = 0; i < RMAXCOL; i++) {
      if (!col[i])
         continue;
      rp.colorAttachments[i].texture = r->mscol[i] ? r->mscol[i] : col[i];
      rp.colorAttachments[i].loadAction = MTLLoadActionClear;
      rp.colorAttachments[i].storeAction = MTLStoreActionStore;
      if (r->mscol[i]) {   /* round 13: resolved into the target read back */
         rp.colorAttachments[i].resolveTexture = col[i];
         rp.colorAttachments[i].storeAction = MTLStoreActionMultisampleResolve;
      }
      rp.colorAttachments[i].clearColor = MTLClearColorMake(clear_col[0], clear_col[1], clear_col[2], clear_col[3]);
   }
   if (r->tile_ps) {
      rp.tileWidth = 16;
      rp.tileHeight = 16;
   }
   if (t->spos)   /* round 19: programmable sample positions */
      [rp setSamplePositions:t->spos count:t->samples];
   if (t->views > 1)   /* round 19: an amplified pass over the targets' layers */
      rp.renderTargetArrayLength = t->views;
   if (depth) {
      rp.depthAttachment.texture = depth;
      rp.depthAttachment.loadAction = MTLLoadActionClear;
      rp.depthAttachment.storeAction = MTLStoreActionStore;
      rp.depthAttachment.clearDepth = 1.0;
      if (t->stencil) {
         rp.stencilAttachment.texture = depth;
         rp.stencilAttachment.loadAction = MTLLoadActionClear;
         rp.stencilAttachment.storeAction = MTLStoreActionStore;
         rp.stencilAttachment.clearStencil = 0;
      }
   }
   if (t->tess && r->tfac_cps) {
      /* the factors from a kernel first, one thread per patch (r_tess_tri) */
      id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
      [ce setComputePipelineState:r->tfac_cps];
      [ce setBuffer:r->tfac offset:0 atIndex:0];
      [ce setBuffer:r->tfac_in offset:0 atIndex:1];
      [ce dispatchThreads:MTLSizeMake(t->tess->patches, 1, 1) threadsPerThreadgroup:MTLSizeMake(t->tess->patches, 1, 1)];
      [ce endEncoding];
   }
   if (r->pre_cps) {
      /* a kernel first, with nothing bound (r_dummy.metal rdw_k: it writes through the dummies) */
      id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
      [ce setComputePipelineState:r->pre_cps];
      [ce dispatchThreads:MTLSizeMake(r->pre_threads, 1, 1) threadsPerThreadgroup:MTLSizeMake(r->pre_threads, 1, 1)];
      [ce endEncoding];
   }
   id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
   [re setRenderPipelineState:ps];
   if (t->views > 1) {   /* round 19: view i to layer i, viewport 0 */
      MTLVertexAmplificationViewMapping m[8];
      for (unsigned v = 0; v < t->views && v < 8; v++)
         m[v] = (MTLVertexAmplificationViewMapping){ 0, v };
      [re setVertexAmplificationCount:t->views viewMappings:m];
   }
   if (ds)
      [re setDepthStencilState:ds];
   if (t->stencil)
      [re setStencilReferenceValue:0x5a];   /* what an export replaces */
   [re setCullMode:MTLCullModeNone];
   const MTLRenderStages both = MTLRenderStageVertex | MTLRenderStageFragment;
   for (unsigned i = 0; i < RMAXBUF; i++) {
      if (r->vbuf[i] && (r->vbuf_ab >> i & 1))
         [re useResource:r->vbuf[i] usage:MTLResourceUsageRead stages:both];
      else if (r->vbuf[i])
         [re setVertexBuffer:r->vbuf[i] offset:0 atIndex:i];
      if (r->fbuf[i] && (r->fbuf_ab >> i & 1))
         [re useResource:r->fbuf[i] usage:MTLResourceUsageRead stages:both];
      else if (r->fbuf[i])
         [re setFragmentBuffer:r->fbuf[i] offset:r->fbuf_off[i] atIndex:i];
   }
   for (unsigned i = 0; i < RMAXTEX; i++) {
      if (r->ftex[i] && (r->ftex_ab >> i & 1))
         [re useResource:r->ftex[i] usage:MTLResourceUsageRead stages:both];
      else if (r->ftex[i])
         [re setFragmentTexture:r->ftex[i] atIndex:i];
   }
   for (unsigned i = 0; i < RMAXSAMP; i++)
      if (r->fsamp[i] && !(r->fsamp_ab >> i & 1))
         [re setFragmentSamplerState:r->fsamp[i] atIndex:i];
   if (t->tess)
      [re setTessellationFactorBuffer:r->tfac offset:0 instanceStride:0];
   if (t->mesh) {
      /* round 20: the vertex buffers to the object and mesh stages; the draw */
      for (unsigned i = 0; i < RMAXBUF; i++)
         if (r->vbuf[i]) {
            if (t->mesh->obj) [re setObjectBuffer:r->vbuf[i] offset:0 atIndex:i];
            [re setMeshBuffer:r->vbuf[i] offset:0 atIndex:i];
         }
      const MTLSize tg = MTLSizeMake(t->mesh->tg, 1, 1);
      for (unsigned k = 0; k < n; k++) {
         if (t->mesh->indirect) {
            const uint32_t g[3] = { t->mesh->groups, 1, 1 };
            if (!r->mind) r->mind = rbuf(g, sizeof g);
            [re drawMeshThreadgroupsWithIndirectBuffer:r->mind indirectBufferOffset:0 threadsPerObjectThreadgroup:tg threadsPerMeshThreadgroup:tg];
         } else
            [re drawMeshThreadgroups:MTLSizeMake(t->mesh->groups, 1, 1) threadsPerObjectThreadgroup:tg threadsPerMeshThreadgroup:tg];
      }
      [re endEncoding];
      return;
   }
   for (unsigned k = 0; k < n; k++) {
      if (t->tess)
         [re drawPatches:t->tess->cps patchStart:0 patchCount:t->tess->patches patchIndexBuffer:nil patchIndexBufferOffset:0
           instanceCount:t->tess->instances baseInstance:0];
      else if (t->instances > 1 || t->base_instance)
         [re drawPrimitives:t->prim vertexStart:t->vstart vertexCount:t->vcount instanceCount:t->instances baseInstance:t->base_instance];
      else
         [re drawPrimitives:t->prim vertexStart:t->vstart vertexCount:t->vcount];
   }
   if (r->tile_ps) {
      /* the tile function over the pass's tiles after the draws (r_tile) */
      [re setRenderPipelineState:r->tile_ps];
      [re setTileBytes:&r->tile_g length:sizeof r->tile_g atIndex:0];
      [re dispatchThreadsPerTile:MTLSizeMake(16, 16, 1)];
   }
   [re endEncoding];
}

/* the attachments and the depth target into the buffers the checks read */
static void
rreadback(id<MTLCommandBuffer> cb, const struct rtest *t, struct rrun *r, id<MTLTexture> *col, id<MTLTexture> depth)
{
   id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
   for (unsigned i = 0; i < RMAXCOL; i++)
      if (col[i])
         for (unsigned l = 0; l < (t->views > 1 ? t->views : 1u); l++)   /* round 19: each layer of an amplified pass's */
            [be copyFromTexture:col[i] sourceSlice:l sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(RW, RH, 1)
                       toBuffer:r->back[i] destinationOffset:(NSUInteger)l * RW * RH * rbpp(t->col[i]) destinationBytesPerRow:(NSUInteger)RW * rbpp(t->col[i])
        destinationBytesPerImage:(NSUInteger)RW * RH * rbpp(t->col[i])];
   if (depth && t->stencil) {   /* round 13: a depth-stencil target, each plane on its own */
      [be copyFromTexture:depth sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(RW, RH, 1)
                 toBuffer:r->dback destinationOffset:0 destinationBytesPerRow:(NSUInteger)RW * 4 destinationBytesPerImage:(NSUInteger)RW * RH * 4
                  options:MTLBlitOptionDepthFromDepthStencil];
      [be copyFromTexture:depth sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(RW, RH, 1)
                 toBuffer:r->sback destinationOffset:0 destinationBytesPerRow:(NSUInteger)RW destinationBytesPerImage:(NSUInteger)RW * RH
                  options:MTLBlitOptionStencilFromDepthStencil];
   } else if (depth)
      [be copyFromTexture:depth sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(RW, RH, 1)
                 toBuffer:r->dback destinationOffset:0 destinationBytesPerRow:(NSUInteger)RW * 4 destinationBytesPerImage:(NSUInteger)RW * RH * 4];
   [be endEncoding];
}

static enum outcome
run_render_test(const struct rtest *t)
{ @autoreleasepool {
   char path[2048], why[256] = "";
   const char *name = t->name;
   /* round 22: the driver's log as it stands before this test (a mesh test reads only its own lines after it) */
   snprintf(path, sizeof path, "%s/driver.log", out_dir);
   const long log0 = t->mesh ? count_lines(path) : 0;
   snprintf(path, sizeof path, "%s/%s.metallib", air_dir, t->air);
   if (t->needs_env && !(getenv(t->needs_env) && !strcmp(getenv(t->needs_env), "1"))) {   /* an opt-in of the plugin's (r_tile) */
      printf("%-16s SKIPPED  needs %s=1\n", name, t->needs_env);
      fprintf(rtsv, "%s\tnone\tSKIPPED\t\t\t\t\t0\tneeds %s=1\t%s\n", name, t->needs_env, t->tolerance);
      return SKIPPED;
   }
   if (t->unless_env && getenv(t->unless_env) && !strcmp(getenv(t->unless_env), "1")) {   /* round 26 */
      printf("%-16s SKIPPED  with %s=1\n", name, t->unless_env);
      fprintf(rtsv, "%s\tnone\tSKIPPED\t\t\t\t\t0\twith %s=1\t%s\n", name, t->unless_env, t->tolerance);
      return SKIPPED;
   }
   if (!strcmp(t->air, "sa_text") && access(path, R_OK) != 0) {   /* round 26: the system's text fragment: PLUGIN_RUN_EXTRA_AIR */
      printf("%-16s SKIPPED  no %s.metallib (PLUGIN_RUN_EXTRA_AIR)\n", name, t->air);
      fprintf(rtsv, "%s\tnone\tSKIPPED\t\t\t\t\t0\tno library\t%s\n", name, t->tolerance);
      return SKIPPED;
   }
   if (!strcmp(t->air, "qc_blit") && access(path, R_OK) != 0) {   /* QuartzCore's functions: PLUGIN_RUN_EXTRA_AIR */
      printf("%-16s SKIPPED  no %s.metallib (PLUGIN_RUN_EXTRA_AIR)\n", name, t->air);
      fprintf(rtsv, "%s\tnone\tSKIPPED\t\t\t\t\t0\tno library\t%s\n", name, t->tolerance);
      return SKIPPED;
   }
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   if (!lib) {
      printf("%-16s FAIL     no library from %s: %s\n", name, path, e.localizedDescription.UTF8String ?: "?");
      fprintf(rtsv, "%s\tnone\tFAIL\t\t\t\t\t0\tno library\t%s\n", name, t->tolerance);
      return FAIL;
   }
   uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
   id<MTLFunction> vf = nil, ff = nil;
   if (t->fc) {
      MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
      for (unsigned i = 0; i < t->fc->n; i++)
         [cv setConstantValue:t->fc->v[i].bytes type:t->fc->v[i].size == 1 ? MTLDataTypeBool : t->fc->v[i].size == 12 ? MTLDataTypeInt3 : MTLDataTypeUInt atIndex:t->fc->v[i].index];
      if (t->fc_both)
         vf = [lib newFunctionWithName:@(t->vfn) constantValues:cv error:&e];
      ff = t->ffn ? [lib newFunctionWithName:@(t->ffn) constantValues:cv error:&e] : nil;
      [cv release];
   }
   id<MTLLibrary> vlib = nil;
   if (!vf && t->vair) {   /* round 26: the vertex function from a library of its own */
      char vp[2048];
      snprintf(vp, sizeof vp, "%s/%s.metallib", air_dir, t->vair);
      vlib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(vp)] error:&e];
      vf = [vlib newFunctionWithName:@(t->vfn)];
   }
   if (!vf)
      vf = [lib newFunctionWithName:@(t->vfn)];
   if (!t->fc && t->ffn)   /* round 14: no fragment function (r_nofrag) */
      ff = [lib newFunctionWithName:@(t->ffn)];
   const double fn_ms = ms_since(t0);
   MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
   d.vertexFunction = vf;
   d.fragmentFunction = ff;
   id<MTLLibrary> llib = nil;
   id<MTLFunction> lfn = nil;
   if (t->linked_air) {
      snprintf(path, sizeof path, "%s/%s.metallib", air_dir, t->linked_air);
      llib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
      lfn = [llib newFunctionWithName:@(t->linked_fn)];
      if (!lfn) {
         printf("%-16s FAIL     no linked function %s in %s\n", name, t->linked_fn, path);
         fprintf(rtsv, "%s\tnone\tFAIL\t\t\t\t\t0\tno linked function\t%s\n", name, t->tolerance);
         [llib release]; [d release]; [vf release]; [ff release]; [lib release];
         return FAIL;
      }
      MTLLinkedFunctions *lf = [MTLLinkedFunctions linkedFunctions];
      lf.functions = @[ lfn ];
      d.fragmentLinkedFunctions = lf;
   }
   for (unsigned i = 0; i < RMAXCOL; i++)
      d.colorAttachments[i].pixelFormat = t->col[i];
   if (t->samples > 1)
      d.rasterSampleCount = t->samples;   /* round 13 */
   d.depthAttachmentPixelFormat = t->depth ? t->depth : MTLPixelFormatInvalid;
   if (t->stencil)
      d.stencilAttachmentPixelFormat = t->depth;
   if (t->prim == MTLPrimitiveTypePoint)
      d.inputPrimitiveTopology = MTLPrimitiveTopologyClassPoint;
   if (t->views > 1)   /* round 19 */
      d.maxVertexAmplificationCount = t->views;
   if (t->pdesc)
      t->pdesc(d);
   if (t->tess) {
      d.tessellationPartitionMode = t->tess->part;
      d.tessellationOutputWindingOrder = t->tess->wind;
      d.tessellationFactorStepFunction = MTLTessellationFactorStepFunctionPerPatch;
      d.tessellationFactorFormat = MTLTessellationFactorFormatHalf;
      d.maxTessellationFactor = 16;
   }
   if (t->vdesc) {
      MTLVertexDescriptor *vd = [MTLVertexDescriptor vertexDescriptor];
      t->vdesc(vd);
      d.vertexDescriptor = vd;
   }
   t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
   id<MTLRenderPipelineState> ps = nil;
   if (t->mesh) {
      /* round 20: a mesh pipeline: vf is the mesh function, the object function from the same library */
      id<MTLFunction> of = t->mesh->obj ? [lib newFunctionWithName:@(t->mesh->obj)] : nil;
      MTLMeshRenderPipelineDescriptor *md = [MTLMeshRenderPipelineDescriptor new];
      md.objectFunction = of;
      md.meshFunction = vf;
      md.fragmentFunction = ff;
      for (unsigned i = 0; i < RMAXCOL; i++)
         md.colorAttachments[i].pixelFormat = t->col[i];
      md.maxTotalThreadsPerMeshThreadgroup = t->mesh->tg;
      if (of) {
         md.maxTotalThreadsPerObjectThreadgroup = t->mesh->tg;
         md.payloadMemoryLength = 64;
         md.maxTotalThreadgroupsPerMeshGrid = 16;
      }
      if (vf && ff && (of || !t->mesh->obj))
         ps = [dev newRenderPipelineStateWithMeshDescriptor:md options:MTLPipelineOptionNone reflection:NULL error:&e];
      [md release]; [of release];
   } else
      ps = vf && (ff || !t->ffn) ? [dev newRenderPipelineStateWithDescriptor:d error:&e] : nil;
   const double ps_ms = ms_since(t0);
   [d release];
   const int road = ps && rroad_ivar ? *((const uint8_t *)(__bridge void *)plugin_object(ps) + ivar_getOffset(rroad_ivar)) : ps ? 0 : -1;
   const char *road_name = road == 1 ? "nir" : road == 0 ? "spirv" : "none";
   /* a stage that calls visible functions is the pipeline's linked function (its _linkedVert, _linkedFrag), the
    * descriptor's own one deferred to the link and never translated (_needsLink, no SPIR-V) */
   id cvf = ps ? stage_made(ps, vf, "_linkedVert") : vf, cff = ps ? stage_made(ps, ff, "_linkedFrag") : ff;
   const char *made_v = spirv_made_stage(cvf, t->mesh != NULL), *made_f = spirv_made(cff);
   if (ps && road == 1 && no_spirv_all() && (made_v || made_f)) {
      printf("%-16s FAIL     on the road, but %s (%s; PLUGIN_RUN_NO_SPIRV=1, not drawn)\n", name, made_v ? made_v : made_f,
             made_v ? "its vertex function" : "its fragment function");
      fprintf(rtsv, "%s\tnir\tFAIL\t%.3f\t%.3f\t\t\t0\tthe translator ran\t%s\n", name, fn_ms, ps_ms, t->tolerance);
      [ps release]; [vf release]; [ff release]; [lib release];
      return FAIL;
   }
   if (ps && t->spirv_road && road == 1) {
      /* not drawn: what the road must refuse may fault the GPU on it */
      printf("%-16s FAIL     took the AIR-to-NIR road, which must refuse it (not drawn)\n", name);
      fprintf(rtsv, "%s\tnir\tFAIL\t%.3f\t%.3f\t\t\t0\ttook the road\t%s\n", name, fn_ms, ps_ms, t->tolerance);
      [ps release]; [vf release]; [ff release]; [lib release];
      return FAIL;
   }
   if (!ps && t->road_only && getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0")) {
      printf("%-16s SKIPPED  on the SPIR-V road: %s\n", name, t->road_only);
      fprintf(rtsv, "%s\tspirv\tSKIPPED\t\t\t\t\t0\t%s\t%s\n", name, t->road_only, t->tolerance);
      [vf release]; [ff release]; [lib release];
      return SKIPPED;
   }
   /* the road is on unless NVMTL_AIR_NIR=0; since round 19 (NVK version 13) a fragment that reads [[color(n)]] takes it
    * with framebuffer fetch by copies too (NVMTL_FETCH_COPY=1: r_rog's, r_fetch's) */
   const bool road_on = !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0"));
   if (ps && t->road && road_on && road != 1) {
      /* a pipeline the road must make (round 10's): the SPIR-V road's is a failure here */
      printf("%-16s FAIL     took the SPIR-V road, which it must not with the road on (not drawn)\n", name);
      fprintf(rtsv, "%s\t%s\tFAIL\t%.3f\t%.3f\t\t\t0\ttook the SPIR-V road\t%s\n", name, road_name, fn_ms, ps_ms, t->tolerance);
      [ps release]; [vf release]; [ff release]; [lib release];
      return FAIL;
   }
   if (!ps) {
      printf("%-16s FAIL     no pipeline: %s\n", name, e.localizedDescription.UTF8String ?: (vf && ff ? "?" : "no function"));
      fprintf(rtsv, "%s\tnone\tFAIL\t%.3f\t%.3f\t\t\t0\tno pipeline\t%s\n", name, fn_ms, ps_ms, t->tolerance);
      [vf release]; [ff release]; [lib release];
      return FAIL;
   }
   id<MTLDepthStencilState> ds = nil;
   if (t->depth) {
      MTLDepthStencilDescriptor *dd = [MTLDepthStencilDescriptor new];
      dd.depthCompareFunction = t->stencil ? MTLCompareFunctionAlways : MTLCompareFunctionLess;
      dd.depthWriteEnabled = YES;
      if (t->stencil) {   /* round 13: the stencil the draw replaces with the value its fragments export */
         MTLStencilDescriptor *sd = [MTLStencilDescriptor new];
         sd.stencilCompareFunction = MTLCompareFunctionAlways;
         sd.stencilFailureOperation = sd.depthFailureOperation = MTLStencilOperationKeep;
         sd.depthStencilPassOperation = MTLStencilOperationReplace;
         sd.readMask = sd.writeMask = 0xff;
         dd.frontFaceStencil = sd;
         dd.backFaceStencil = sd;
         [sd release];
      }
      ds = [dev newDepthStencilStateWithDescriptor:dd];
      [dd release];
   }
   struct rrun r;
   memset(&r, 0, sizeof r);
   r.t = t;
   r.lib = lib;
   rng_state = 0x9e3779b9u ^ (uint32_t)strlen(t->name) * 2654435761u;
   t->setup(&r);
   id<MTLTexture> col[RMAXCOL] = { nil }, depth = nil;
   for (unsigned i = 0; i < RMAXCOL; i++)
      if (t->col[i]) {
         col[i] = rtarget_layers(t->col[i], t->views);
         if (t->samples > 1) {   /* round 13: the multisampled target the pass draws into, resolved into col[i] */
            MTLTextureDescriptor *md = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:t->col[i] width:RW height:RH mipmapped:NO];
            md.textureType = MTLTextureType2DMultisample;
            md.sampleCount = t->samples;
            md.usage = MTLTextureUsageRenderTarget;
            md.storageMode = MTLStorageModePrivate;
            r.mscol[i] = [dev newTextureWithDescriptor:md];
         }
         r.back[i] = rbuf(NULL, (size_t)RW * RH * rbpp(t->col[i]) * (t->views > 1 ? t->views : 1u));
      }
   if (t->depth) {
      depth = rtarget(t->depth);
      r.dback = rbuf(NULL, (size_t)RW * RH * 4);
      if (t->stencil)
         r.sback = rbuf(NULL, (size_t)RW * RH);
   }
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   bool up = false;
   for (unsigned i = 0; i < RMAXTEX; i++)
      up |= r.tstage[i] != nil;
   if (up) {
      id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
      for (unsigned i = 0; i < RMAXTEX; i++) {
         /* every level a setup staged (tlevels, one after the other in tstage) */
         size_t off = 0;
         for (unsigned m = 0; r.tstage[i] && m < (r.tlevels[i] ? r.tlevels[i] : 1u); m++) {
            const unsigned w = r.tw[i] >> m ? r.tw[i] >> m : 1, h = r.th[i] >> m ? r.th[i] >> m : 1;
            [be copyFromBuffer:r.tstage[i] sourceOffset:off sourceBytesPerRow:(NSUInteger)w * r.tbpp[i]
               sourceBytesPerImage:(NSUInteger)w * h * r.tbpp[i] sourceSize:MTLSizeMake(w, h, 1)
                         toTexture:r.ftex[i] destinationSlice:0 destinationLevel:m destinationOrigin:MTLOriginMake(0, 0, 0)];
            off += (size_t)w * h * r.tbpp[i];
         }
      }
      [be endEncoding];
   }
   rencode(cb, t, &r, ps, ds, col, depth, 1);
   rreadback(cb, t, &r, col, depth);
   bool submitted = submit(cb, name, why, sizeof why);
   bool ok = submitted;
   if (ok && corrupt) {
      for (unsigned i = 0; i < RMAXCOL; i++)
         if (r.back[i])
            ((uint8_t *)r.back[i].contents)[(40 * RW + 30) * rbpp(t->col[i]) + 2] ^= 0x40;   /* a pixel no test skips */
      if (r.dback)
         ((uint8_t *)r.dback.contents)[(40 * RW + 30) * 4 + 2] ^= 0x40;
      if (r.sback)
         ((uint8_t *)r.sback.contents)[40 * RW + 30] ^= 0x40;
   }
   if (ok) {
      ok = t->check(&r);
      if (!ok)
         snprintf(why, sizeof why, "%s", r.why);
   }
   /* round 20: a mesh pipeline's lowered kernels (its mesh and object functions) must have taken the road too: the
    * driver's log names any kernel made on the SPIR-V road */
   if (ok && t->mesh && t->road && !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0"))) {
      char lp[2048], line[4096], k1[256], k2[256];
      snprintf(lp, sizeof lp, "%s/driver.log", out_dir);
      snprintf(k1, sizeof k1, "SPIR-V road in plugin_run: kernel %s:", t->vfn);
      snprintf(k2, sizeof k2, "SPIR-V road in plugin_run: kernel %s:", t->mesh->obj ? t->mesh->obj : "-");
      /* and the plugin lowered it (nvmtl_mesh_lower.h), every stage on the road: each "mesh pipeline: "<fn>" mode" line
       * says so */
      char km[256], want[256];
      snprintf(km, sizeof km, "mesh pipeline: \"%s\" mode ", t->vfn);
      snprintf(want, sizeof want, "lowered by the plugin (kernel on the road, vertex on the road)");
      unsigned seen = 0;
      long at = 0;
      FILE *lf = fopen(lp, "r");
      while (lf && ok && fgets(line, sizeof line, lf)) {
         /* round 22: with PLUGIN_RUN_NO_SPIRV=1, the generated vertex function's SPIR-V made for this test's
          * pipelines (its kept-buffer answer asked of the translator) */
         if (at++ >= log0 && no_spirv_all() &&
             (strstr(line, "SPIR-V road in plugin_run: vertex m2v_mesh_vs:") ||
              strstr(line, "vertex m2v_mesh_vs translated to SPIR-V now"))) {
            ok = false;
            snprintf(why, sizeof why, "the driver's log has \"%.200s\" (the lowered vertex function's SPIR-V was made; "
                     "PLUGIN_RUN_NO_SPIRV=1)", strstr(line, "m2v_mesh_vs"));
         } else if (strstr(line, k1) || strstr(line, k2)) {
            ok = false;
            snprintf(why, sizeof why, "the driver's log has \"%.200s\" (a lowered kernel took the SPIR-V road)", strstr(line, "SPIR-V road"));
         } else if (strstr(line, km)) {
            seen++;
            if (!strstr(line, want)) {
               ok = false;
               snprintf(why, sizeof why, "the driver's log has \"%.300s\", not %s", strstr(line, km), want);
            }
         }
      }
      if (ok && !seen) {
         ok = false;
         snprintf(why, sizeof why, "the driver's log has no \"%s\" line", km);
      }
      if (lf)
         fclose(lf);
   }
   /* round 13: a pipeline the draw made (a pixel-sampler variant) must have taken the road, as the driver's log says */
   if (ok && t->variant_log && !(getenv("NVMTL_AIR_NIR") && !strcmp(getenv("NVMTL_AIR_NIR"), "0")) &&
       !(t->needs_cbuf && getenv("NVMTL_UNIFORM_CBUF") && !strcmp(getenv("NVMTL_UNIFORM_CBUF"), "0"))) {
      char lp[2048], line[4096];
      snprintf(lp, sizeof lp, "%s/driver.log", out_dir);
      FILE *lf = fopen(lp, "r");
      bool seen = false;
      while (lf && !seen && fgets(line, sizeof line, lf))
         seen = strstr(line, t->variant_log) != NULL;
      if (lf)
         fclose(lf);
      if (!seen) {
         ok = false;
         snprintf(why, sizeof why, "the driver's log has no \"%s\" (the draw's pipeline took the SPIR-V road)", t->variant_log);
      }
   }
   /* PLUGIN_RUN_REPEAT=<n>: the draw n times, each in its own command buffer into the same targets, every one read back
    * and checked; the first that fails ends it (a check of a result that changes from run to run) */
   const unsigned repeat = getenv("PLUGIN_RUN_REPEAT") ? (unsigned)strtoul(getenv("PLUGIN_RUN_REPEAT"), NULL, 10) : 1;
   for (unsigned rep = 1; ok && !corrupt && rep < repeat; rep++) {
      @autoreleasepool {
         for (unsigned i = 0; i < RMAXCOL; i++)
            if (r.back[i])
               memset(r.back[i].contents, 0, (size_t)RW * RH * rbpp(t->col[i]));
         id<MTLCommandBuffer> rcb = [queue commandBuffer];
         rencode(rcb, t, &r, ps, ds, col, depth, 1);
         rreadback(rcb, t, &r, col, depth);
         submitted = submit(rcb, name, why, sizeof why);
         ok = submitted && t->check(&r);
         if (submitted && !ok)
            snprintf(why, sizeof why, "draw %u of %u: %s", rep + 1, repeat, r.why);
      }
   }
   /* a failed check, or every one with PLUGIN_RUN_DUMP=1: the attachments as read back, OUTDIR/<test>.att<i>.bin (RW x
    * RH texels of the attachment's format), to compare with a run that passed */
   if (submitted && (!ok || (getenv("PLUGIN_RUN_DUMP") && getenv("PLUGIN_RUN_DUMP")[0] == '1')))
      for (unsigned i = 0; i < RMAXCOL; i++)
         if (r.back[i]) {
            char dp[1024];
            snprintf(dp, sizeof dp, "%s/%s.att%u.bin", out_dir, name, i);
            FILE *df = fopen(dp, "wb");
            if (df) {
               fwrite(r.back[i].contents, 1, (size_t)RW * RH * rbpp(t->col[i]) * (t->views > 1 ? t->views : 1u), df);   /* every layer */
               fclose(df);
            }
         }
   /* round 14: and the depth attachment, OUTDIR/<test>.depth.bin (32-bit floats) */
   if (submitted && r.dback && (!ok || (getenv("PLUGIN_RUN_DUMP") && getenv("PLUGIN_RUN_DUMP")[0] == '1'))) {
      char dp[1024];
      snprintf(dp, sizeof dp, "%s/%s.depth.bin", out_dir, name);
      FILE *df = fopen(dp, "wb");
      if (df) {
         fwrite(r.dback.contents, 1, (size_t)RW * RH * 4, df);
         fclose(df);
      }
   }
   if (ok && t->spirv_road && road == 1) {
      ok = false;
      snprintf(why, sizeof why, "took the AIR-to-NIR road, which must refuse it");
   }
   /* GPU time per draw: passes of 1 and of 22 draws, three of each, from the command buffers' GPU times (the plugin's
    * timestamps around each command buffer); (median of 22 - median of 1) / 21 */
   double per_draw = 0, t1[3], t22[3];
   unsigned timed = 0;
   if (!corrupt) {
      for (unsigned k = 0; k < 6; k++) {
         @autoreleasepool {
            id<MTLCommandBuffer> tcb = [queue commandBuffer];
            rencode(tcb, t, &r, ps, ds, col, depth, k < 3 ? 1 : 22);
            char w2[256];
            if (!submit(tcb, name, w2, sizeof w2))
               break;
            const double g = (tcb.GPUEndTime - tcb.GPUStartTime) * 1e6;
            if (k < 3)
               t1[k] = g;
            else
               t22[k - 3] = g;
            timed++;
         }
      }
      if (timed == 6)
         per_draw = (median(t22, 3) - median(t1, 3)) / 21;
   }
   printf("%-16s %s road %-5s functions %.2f ms, pipeline %.2f ms, GPU %.2f us per draw (tolerance %s)%s%s\n", name,
          ok ? "PASS    " : "FAIL    ", road_name, fn_ms, ps_ms, per_draw, t->tolerance, ok ? "" : "  ", ok ? "" : why);
   fprintf(rtsv, "%s\t%s\t%s\t%.3f\t%.3f\t%.2f\t%.2f\t%u\t%s\t%s\n", name, road_name, ok ? "PASS" : "FAIL", fn_ms, ps_ms, per_draw,
           timed == 6 ? median(t1, 3) : 0, timed, ok ? "" : why, t->tolerance);
   fflush(stdout);
   fflush(rtsv);
   for (unsigned i = 0; i < RMAXBUF; i++) {
      [r.vbuf[i] release];
      [r.fbuf[i] release];
   }
   [r.tfac release];
   [r.mind release];
   [r.tfac_in release];
   [r.tfac_cps release];
   [r.pre_cps release];
   [r.tile_ps release];
   for (unsigned i = 0; i < RMAXTEX; i++) {
      [r.ftex[i] release];
      [r.tstage[i] release];
   }
   for (unsigned i = 0; i < RMAXSAMP; i++)
      [r.fsamp[i] release];
   for (unsigned i = 0; i < RMAXCOL; i++) {
      [col[i] release];
      [r.back[i] release];
   }
   [depth release];
   [r.dback release];
   [r.sback release];
   for (unsigned i = 0; i < RMAXCOL; i++)
      [r.mscol[i] release];
   [ds release];
   [ps release];
   [vf release];
   [ff release];
   [lfn release];
   [llib release];
   [lib release];
   return ok ? PASS : FAIL;
} }

#include "fallback_test.h"
#include "mip_test.h"

@protocol PluginDevice <MTLDevice>
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end


/* ---- round 31, PLUGIN_RUN_LINKM=<file>: linked functions made as the plugin makes them ------------------------------ */
/* Each line "library<TAB>function<TAB>linked library<TAB>function[,function...][<TAB>index=hex,index=hex...]": the
 * function made from its .metallib (with those constant values: one byte a bool, 2 a ushort, 4 a uint, 12 an int3, 16 a
 * uint4), the linked functions from theirs, and the plugin's own link of them (its nvmtl_link_stage, which a pipeline's
 * creation calls first: the production path, no switch; nothing is drawn or dispatched). One line each:
 * "LINKM<TAB>function<TAB>linked<TAB>ok|why". The measure reads the driver log's TRANSLATOR-CALL lines for them
 * (tools/air-nir/independence.py log). A path that does not begin with '/' is AIRDIR's. */
static id<MTLFunction>
linkm_function(const char *lib_path, const char *name, const char *consts, char *why, size_t why_n)
{
   char path[1024];
   snprintf(path, sizeof path, "%s%s%s", lib_path[0] == '/' ? "" : air_dir, lib_path[0] == '/' ? "" : "/", lib_path);
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   if (!lib) {
      snprintf(why, why_n, "no library %s: %s", path, e.localizedDescription.UTF8String ?: "?");
      return nil;
   }
   id<MTLFunction> f = nil;
   if (consts && *consts) {
      MTLFunctionConstantValues *cv = [MTLFunctionConstantValues new];
      char *list = strdup(consts), *save = NULL;
      for (char *tok = strtok_r(list, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
         char *eq = strchr(tok, '=');
         uint8_t bytes[16] = { 0 };
         size_t n = 0;
         if (!eq)
            continue;
         for (const char *h = eq + 1; h[0] && h[1] && n < sizeof bytes; h += 2) {
            unsigned b = 0;
            sscanf(h, "%2x", &b);
            bytes[n++] = (uint8_t)b;
         }
         const MTLDataType ty = n == 1 ? MTLDataTypeBool : n == 2 ? MTLDataTypeUShort : n == 12 ? MTLDataTypeInt3 :
                                n == 16 ? MTLDataTypeUInt4 : MTLDataTypeUInt;
         [cv setConstantValue:bytes type:ty atIndex:(NSUInteger)strtoul(tok, NULL, 10)];
      }
      free(list);
      f = [lib newFunctionWithName:@(name) constantValues:cv error:&e];
      [cv release];
   } else
      f = [lib newFunctionWithName:@(name)];
   if (!f)
      snprintf(why, why_n, "no function %s in %s%s%s", name, path, e ? ": " : "", e ? e.localizedDescription.UTF8String : "");
   [lib release];
   return f;
}

static int
run_linkm(const char *plugin, const char *list)
{
   void *h = dlopen(plugin, RTLD_NOW | RTLD_LOCAL | RTLD_NOLOAD);
   id<MTLFunction> (*link_stage)(id<MTLFunction>, MTLLinkedFunctions *, NSArray *, NSError **) =
      h ? (id<MTLFunction> (*)(id<MTLFunction>, MTLLinkedFunctions *, NSArray *, NSError **))dlsym(h, "nvmtl_link_stage") : NULL;
   if (!link_stage) {
      fprintf(stderr, "plugin_run: the plugin has no nvmtl_link_stage\n");
      return 2;
   }
   FILE *f = fopen(list, "r");
   if (!f) {
      fprintf(stderr, "plugin_run: cannot read %s\n", list);
      return 2;
   }
   char line[4096];
   unsigned ok = 0, refused = 0;
   while (fgets(line, sizeof line, f)) {
      line[strcspn(line, "\r\n")] = 0;
      if (!line[0] || line[0] == '#')
         continue;
      char *field[5] = { 0 };
      unsigned nf = 0;
      for (char *q = line; nf < 5; nf++) {
         field[nf] = q;
         char *tab = strchr(q, '\t');
         if (!tab) { nf++; break; }
         *tab = 0;
         q = tab + 1;
      }
      if (nf < 4) {
         printf("LINKM\t%s\t-\tbad line\n", field[0]);
         refused++;
         continue;
      }
      char why[1024] = "";
      @autoreleasepool {
         id<MTLFunction> fn = linkm_function(field[0], field[1], nf > 4 ? field[4] : NULL, why, sizeof why);
         NSMutableArray *cands = [NSMutableArray array];
         char *names = strdup(field[3]), *save = NULL;
         for (char *c = strtok_r(names, ",", &save); c && fn; c = strtok_r(NULL, ",", &save)) {
            id<MTLFunction> cf = linkm_function(field[2], c, NULL, why, sizeof why);
            if (!cf) { [fn release]; fn = nil; break; }
            [cands addObject:cf];
            [cf release];
         }
         free(names);
         if (fn) {
            MTLLinkedFunctions *lf = [MTLLinkedFunctions linkedFunctions];
            lf.functions = cands;
            NSError *e = nil;
            id<MTLFunction> linked = link_stage(fn, lf, nil, &e);
            if (linked)
               ok++;
            else {
               snprintf(why, sizeof why, "the link refused: %s", e.localizedDescription.UTF8String ?: "?");
               refused++;
            }
            [fn release];
         } else
            refused++;
      }
      printf("LINKM\t%s\t%s\t%s\n", field[1], field[3], why[0] ? why : "ok");
      fflush(stdout);
   }
   fclose(f);
   printf("linkm: %u linked, %u not\n", ok, refused);
   {
      const char *xl = NULL;
      for (uint32_t i = 0; i < _dyld_image_count() && !xl; i++)
         if (_dyld_get_image_name(i) && strstr(_dyld_get_image_name(i), "libnvmtl_translate"))
            xl = _dyld_get_image_name(i);
      printf("translator library: %s%s\n", xl ? "loaded " : "not loaded", xl ? xl : "");
   }
   return refused ? 1 : 0;
}

int
main(int argc, char **argv)
{ @autoreleasepool {
   setvbuf(stdout, NULL, _IOLBF, 0);
   if (argc < 5) {
      fprintf(stderr, "usage: plugin_run PLUGIN NVK.dylib AIRDIR OUTDIR [TEST...]\n");
      return 2;
   }
   air_dir = argv[3];
   out_dir = argv[4];
   corrupt = getenv("PLUGIN_RUN_CORRUPT") && getenv("PLUGIN_RUN_CORRUPT")[0] == '1';
   char p[1024];
   /* "fallback": NVK's test hook faults this process's channel once (fallback_test.h); PLUGIN_RUN_FAULT_AT picks the
    * flush (default the 6th) */
   bool fallback = false, fallback_next = false, mipmaps = false;
   int ws_phase = -1;
   for (int a = 5; a < argc; a++) {
      mipmaps |= !strcmp(argv[a], "mipmaps");   /* round 27: by name only (mip_test.h) */
      fallback |= !strcmp(argv[a], "fallback");
      fallback_next |= !strcmp(argv[a], "fallback_next");
      if (!strcmp(argv[a], "ws_marker")) ws_phase = 0;
      if (!strcmp(argv[a], "ws_marker_crash")) ws_phase = 1;
      if (!strcmp(argv[a], "ws_marker_next")) ws_phase = 2;
   }
   if (ws_phase >= 0) {   /* WindowServer's logic in this process (a development plugin only) */
      setenv("NVK_FAULT_INJECT", "ws:2:plugin_run", 1);   /* treated as WindowServer, a clean "minute" of 2 s */
   }
   if (fallback) {
      snprintf(p, sizeof p, "mmu:%s:plugin_run", getenv("PLUGIN_RUN_FAULT_AT") ?: "6");
      setenv("NVK_FAULT_INJECT", p, 1);
   }
   setenv("NVMTL_PROCESS_ENV", "1", 1);
   setenv("NVMTL_ENABLE", "1", 1);
   setenv("NVMTL_ICD_LIB", argv[2], 1);
   snprintf(p, sizeof p, "%s/driver.log", out_dir);
   setenv("NVMTL_LOG_PATH", p, 1);
   /* PLUGIN_RUN_CACHE=<dir>: the caches of an earlier run (its OUTDIR), to measure a second run of the same kernels */
   snprintf(p, sizeof p, "%s/aircache", getenv("PLUGIN_RUN_CACHE") ? getenv("PLUGIN_RUN_CACHE") : out_dir);
   setenv("NVMTL_AIRCACHE", p, 1);
   setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
   setenv("NVMTL_DISPATCH_TIME", "1", 1);
   setenv("TMPDIR", out_dir, 1);
   snprintf(disptime, sizeof disptime, "%s/nvmtl-disptime-%d.log", out_dir, (int)getpid());
   snprintf(p, sizeof p, "%s/results.tsv", out_dir);
   tsv = fopen(p, "w");
   if (!tsv) {
      fprintf(stderr, "plugin_run: cannot write %s\n", p);
      return 2;
   }
   fprintf(tsv, "test\troad\toutcome\tlibrary_ms\tfunction_ms\tpipeline_ms\tgpu_us_median\tgpu_us_max\truns\twhy\n");
   snprintf(p, sizeof p, "%s/render.tsv", out_dir);
   rtsv = fopen(p, "w");
   if (!rtsv) {
      fprintf(stderr, "plugin_run: cannot write %s\n", p);
      return 2;
   }
   fprintf(rtsv, "test\troad\toutcome\tfunctions_ms\tpipeline_ms\tgpu_us_per_draw\tgpu_us_pass_of_one\truns\twhy\ttolerance\n");

   if (objc_lookUpClass("NVMTLDevice")) {
      fprintf(stderr, "plugin_run: a Metal plugin is already loaded in this process\n");
      return 2;
   }
   if (!dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)) {
      fprintf(stderr, "plugin_run: dlopen %s: %s\n", argv[1], dlerror());
      return 2;
   }
   Class cls = objc_lookUpClass("NVMTLDevice");
   Class pscls = objc_lookUpClass("NVMTLComputePipelineState");
   road_ivar = pscls ? class_getInstanceVariable(pscls, "_road") : NULL;   /* a plugin before the road has none: "none" */
   Class rpscls = objc_lookUpClass("NVMTLRenderPipelineState");
   rroad_ivar = rpscls ? class_getInstanceVariable(rpscls, "_road") : NULL;
   if (!cls) {
      fprintf(stderr, "plugin_run: %s has no NVMTLDevice\n", argv[1]);
      return 2;
   }
   io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NVAccel"));
   if (!svc) {
      fprintf(stderr, "plugin_run: no NVAccel service\n");
      return 2;
   }
   int64_t c0[NCOUNTERS], c1[NCOUNTERS];
   read_counters(c0);
   print_counters("at start", c0);
   dev = [(id<PluginDevice>)[cls alloc] initWithAcceleratorPort:svc];
   IOObjectRelease(svc);
   if (!dev) {
      fprintf(stderr, "plugin_run: the plugin made no device\n");
      return 2;
   }
   if (getenv("MTL_DEBUG_LAYER") && !strcmp(getenv("MTL_DEBUG_LAYER"), "1")) {
      Class dbg = objc_lookUpClass("MTLDebugDevice");
      SEL init = sel_registerName("initWithBaseObject:parent:");
      id wrapped = dbg && class_getInstanceMethod(dbg, init) ? ((id(*)(id, SEL, id, id))objc_msgSend)([dbg alloc], init, dev, nil) : nil;
      if (!wrapped) {
         fprintf(stderr, "plugin_run: MTL_DEBUG_LAYER=1 but Metal's MTLDebugDevice did not wrap the device\n");
         return 2;
      }
      dev = wrapped;
      printf("debug layer: the device is a %s over %s (MTL_DEBUG_LAYER_ERROR_MODE=%s, MTL_DEBUG_LAYER_WARNING_MODE=%s)\n",
             object_getClassName(dev), object_getClassName(plugin_object(dev)),
             getenv("MTL_DEBUG_LAYER_ERROR_MODE") ?: "unset", getenv("MTL_DEBUG_LAYER_WARNING_MODE") ?: "unset");
   }
   queue = [dev newCommandQueue];
   printf("device %s, NVMTL_AIR_NIR=%s, corrupt %d\n", dev.name.UTF8String, getenv("NVMTL_AIR_NIR") ?: "unset", corrupt);
   if (getenv("PLUGIN_RUN_LINKM"))
      return run_linkm(argv[1], getenv("PLUGIN_RUN_LINKM"));

   unsigned pass = 0, fail = 0, skipped = 0;
   for (unsigned i = 0; i < sizeof tests / sizeof *tests; i++) {
      bool want = argc == 5;
      for (int a = 5; a < argc; a++)
         want |= !strcmp(argv[a], tests[i].name) || !strcmp(argv[a], "compute");
      if (!want)
         continue;
      switch (run_test(&tests[i])) {
      case PASS: pass++; break;
      case FAIL: fail++; break;
      case SKIPPED: skipped++; break;
      }
   }
   {
      bool want = argc == 5;
      for (int a = 5; a < argc; a++)
         want |= !strcmp(argv[a], "align_misaligned") || !strcmp(argv[a], "compute");
      if (want)
         switch (run_align_test()) {
         case PASS: pass++; break;
         case FAIL: fail++; break;
         case SKIPPED: skipped++; break;
         }
   }
   /* PLUGIN_RUN_TIMES=<n>: each render test n times over, from its setup (new resources, samplers and argument
    * buffers each time) */
   const unsigned times = getenv("PLUGIN_RUN_TIMES") ? (unsigned)strtoul(getenv("PLUGIN_RUN_TIMES"), NULL, 10) : 1;
   for (unsigned i = 0; i < sizeof rtests / sizeof *rtests; i++) {
      bool want = argc == 5;
      for (int a = 5; a < argc; a++)
         want |= !strcmp(argv[a], rtests[i].name) || !strcmp(argv[a], "render");
      if (!want)
         continue;
      for (unsigned n = 0; n < (times ? times : 1); n++)
         switch (run_render_test(&rtests[i])) {
         case PASS: pass++; break;
         case FAIL: fail++; break;
         case SKIPPED: skipped++; break;
         }
   }
   if (ws_phase >= 0)
      switch (run_ws_test(ws_phase)) {
      case PASS: pass++; break;
      case FAIL: fail++; break;
      case SKIPPED: skipped++; break;
      }
   if (mipmaps)
      switch (run_mip_test()) {
      case PASS: pass++; break;
      case FAIL: fail++; break;
      case SKIPPED: skipped++; break;
      }
   if (fallback || fallback_next)
      switch (run_fallback_test(fallback_next && !fallback)) {
      case PASS: pass++; break;
      case FAIL: fail++; break;
      case SKIPPED: skipped++; break;
      }
   fclose(rtsv);
   read_counters(c1);
   print_counters("at end", c1);
   /* round 30: whether this process loaded the translator's library at all (the road's independence, process-wide) */
   {
      const char *xl = NULL;
      for (uint32_t i = 0; i < _dyld_image_count() && !xl; i++)
         if (_dyld_get_image_name(i) && strstr(_dyld_get_image_name(i), "libnvmtl_translate"))
            xl = _dyld_get_image_name(i);
      printf("translator library: %s%s\n", xl ? "loaded " : "not loaded", xl ? xl : "");
   }
   printf("pass %u, fail %u, skipped %u\n", pass, fail, skipped);
   fclose(tsv);
   return fail ? 1 : 0;
} }
