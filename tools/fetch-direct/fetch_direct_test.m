// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// fetch_direct_test PLUGIN NVK.dylib METALLIB OUTDIR: framebuffer fetch read directly with fetch off (3.0.49), on a
// development build of the plugin (opened here, its NVMTLDevice made over the NVAccel service as plugin_run.m does;
// nothing installed is loaded). Run it with NVMTL_NO_FBFETCH=1 (WindowServer's setting): a fragment that reads
// [[color(n)]] then reads the open pass's own attachment (nvmtl_vk.c, nvmtl_fetch_direct_on). Each case draws into its
// targets, reads them back and compares every pixel with a CPU model of the same draws (each draw, and each instance of
// a draw, sees what the ones before it wrote):
//   tiled       BGRA8 private target: a fill, a read of two overlapping instances (the second reads the first: the
//               draw is split one triangle at a time), a fill, a read (draws before and after in one pass)
//   rgba16f     the same on RGBA16F, read as float4
//   r16f, r32f  the mask formats, one channel
//   linear      a BGRA8 texture of a buffer (a linear image NVK draws itself: 256-byte rows, aligned), alone in its pass
//   mixed-own   a linear BGRA8 attachment beside a tiled one, the pass begun by the reading pipeline (tiled stand-ins)
//   mixed-join  the same pass begun by a pipeline that does not read; the reading one joins it (the pass begins again
//               through stand-ins)
//   pathblit    path_blit's shape: two BGRA8 colours and an R16F mask, three reads of color(2) accumulating coverage,
//               fills between them
//   inplace     inplace_copy's shape: colour 0 written to a texture at the pixel, no colour output
//   noatt       color(1) read in a pass with colour 0 only: zeros (the dummy image), colour 0 read as it is
// With FD_EXPECT=zeros (NVMTL_FETCH_DIRECT=0, 3.0.48's zeros) each case that reads an attachment the pass has must FAIL:
// that is the check that the case shows the change. FD_COST=1 then measures a pass of 200 reading draws (GPU time, the
// median of 5): full-target draws and 64x64 ones on a 512x512 BGRA8 target, and the mixed pass of 200 reads.
// Prints one line per case and "pass N fail M"; exit 1 when a case is not as expected. NVRM's four fault counters are
// read before and after; a rise is a failure.
// Build: clang -fobjc-arc -framework Foundation -framework Metal -framework IOKit -o fetch_direct_test fetch_direct_test.m
// (tools/fetch-direct/run.sh compiles fd.metal and runs it on both roads in each mode).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <math.h>
#include <sys/sysctl.h>

enum { FILL4, READ4, READ4F, READ1H, READ1F, FILL1, READ2, FILL2, PATHBLIT, FILL3, INPLACE, NOATT, NFN };
static const char *fname[NFN] = { "fd_fill4", "fd_read4", "fd_read4f", "fd_read1h", "fd_read1f", "fd_fill1", "fd_read2", "fd_fill2",
                                  "fd_pathblit", "fd_fill3", "fd_inplace", "fd_noatt" };
#define W 64
#define H 64
static const float FULL[4] = { -1, -1, 1, 1 }, LEFT[4] = { -1, -1, 0, 1 }, TOP[4] = { -1, 0, 1, 1 }, RIGHT[4] = { 0, -1, 1, 1 };
struct draw { int fn; const float *rect; float k[4]; unsigned inst; };
struct fcase {
   const char *name;
   unsigned natt;
   MTLPixelFormat fmt[3];
   uint32_t linear;              /* attachments that are textures of a buffer (linear) */
   float clear[3][4];
   struct draw d[8]; unsigned nd;
   bool reads_present;           /* reads an attachment the pass has: fails with 3.0.48's zeros */
};
#define K(z, w) { 1.0f / W, 1.0f / H, z, w }
static const struct fcase cases[] = {
   { "tiled", 1, { MTLPixelFormatBGRA8Unorm }, 0, { { 0.2f, 0.4f, 0.6f, 0.8f } },
     { { FILL4, LEFT, { 0.1f, 0.3f, 0.5f, 0.7f }, 1 }, { READ4, FULL, K(0.25f, 0.5f), 2 }, { FILL4, TOP, { 0.9f, 0.1f, 0.2f, 1 }, 1 }, { READ4, FULL, K(0.6f, 0), 1 } }, 4, true },
   { "rgba16f", 1, { MTLPixelFormatRGBA16Float }, 0, { { 0.2f, 0.4f, 0.6f, 0.8f } },
     { { FILL4, LEFT, { 0.1f, 0.3f, 0.5f, 0.7f }, 1 }, { READ4F, FULL, K(0.25f, 0.5f), 2 }, { FILL4, TOP, { 0.9f, 0.1f, 2.5f, 1 }, 1 }, { READ4F, FULL, K(0.6f, 0), 1 } }, 4, true },
   { "r16f", 1, { MTLPixelFormatR16Float }, 0, { { 0.1f } },
     { { FILL1, LEFT, { 0.6f }, 1 }, { READ1H, FULL, K(0.125f, 0.25f), 2 }, { FILL1, TOP, { 0.3f }, 1 }, { READ1H, FULL, K(0.05f, 0), 1 } }, 4, true },
   { "r32f", 1, { MTLPixelFormatR32Float }, 0, { { 0.1f } },
     { { FILL1, LEFT, { 0.6f }, 1 }, { READ1F, FULL, K(0.125f, 0.25f), 2 }, { FILL1, TOP, { 0.3f }, 1 }, { READ1F, FULL, K(0.05f, 0), 1 } }, 4, true },
   { "linear", 1, { MTLPixelFormatBGRA8Unorm }, 1, { { 0.2f, 0.4f, 0.6f, 0.8f } },
     { { FILL4, LEFT, { 0.1f, 0.3f, 0.5f, 0.7f }, 1 }, { READ4, FULL, K(0.25f, 0.5f), 2 }, { FILL4, TOP, { 0.9f, 0.1f, 0.2f, 1 }, 1 }, { READ4, FULL, K(0.6f, 0), 1 } }, 4, true },
   { "mixed-own", 2, { MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm }, 1, { { 0.2f, 0.4f, 0.6f, 0.8f }, { 0.5f, 0.5f, 0.5f, 0.5f } },
     { { READ2, FULL, K(0.25f, 0.5f), 2 }, { FILL2, LEFT, { 0.1f, 0.3f, 0.5f, 0.7f }, 1 }, { READ2, FULL, K(0.6f, 0), 1 } }, 3, true },
   { "mixed-join", 2, { MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm }, 1, { { 0.2f, 0.4f, 0.6f, 0.8f }, { 0.5f, 0.5f, 0.5f, 0.5f } },
     { { FILL2, LEFT, { 0.1f, 0.3f, 0.5f, 0.7f }, 1 }, { READ2, FULL, K(0.25f, 0.5f), 2 }, { FILL2, TOP, { 0.9f, 0.1f, 0.2f, 1 }, 1 }, { READ2, FULL, K(0.6f, 0), 1 } }, 4, true },
   { "pathblit", 3, { MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm, MTLPixelFormatR16Float }, 0,
     { { 0.2f, 0.4f, 0.6f, 0.8f }, { 0.5f, 0.5f, 0.5f, 0.5f }, { 0.0f } },
     { { PATHBLIT, FULL, K(0.5f, 0), 1 }, { FILL3, LEFT, { 0.1f, 0.3f, 0.5f, 0.375f }, 1 }, { PATHBLIT, RIGHT, K(0.25f, 0), 1 }, { PATHBLIT, FULL, K(0.75f, 0), 1 } }, 4, true },
   { "inplace", 1, { MTLPixelFormatBGRA8Unorm }, 0, { { 0.2f, 0.4f, 0.6f, 0.8f } },
     { { FILL4, LEFT, { 0.1f, 0.3f, 0.5f, 0.7f }, 1 }, { INPLACE, FULL, { 0 }, 1 } }, 2, true },
   { "noatt", 1, { MTLPixelFormatBGRA8Unorm }, 0, { { 0.2f, 0.4f, 0.6f, 0.8f } },
     { { NOATT, FULL, K(0.25f, 0), 1 } }, 1, true },
};
#define NCASE (sizeof cases / sizeof cases[0])

static id<MTLDevice> dev;
static id<MTLLibrary> lib;
static id<MTLCommandQueue> queue;
static int npass, nfail;

static void counters(int64_t *v)
{
   const char *n[4] = { "debug.nvrm_xid_count", "debug.nvrm_chan_recovered", "debug.nvrm_chan_gave_up", "debug.nvrm_chan_dropped" };
   for (int i = 0; i < 4; i++) { uint64_t raw = 0; size_t l = sizeof raw; v[i] = sysctlbyname(n[i], &raw, &l, NULL, 0) ? -1 : (l == 4 ? (int64_t)(int32_t)raw : (int64_t)raw); }
}
/* half rounding (round to nearest even), for the model of a 16-bit float target */
static float hround(float f) { return (float)(_Float16)f; }
static float q8(float x) { return (float)lrintf(fminf(fmaxf(x, 0.0f), 1.0f) * 255.0f) / 255.0f; }
static unsigned nch(MTLPixelFormat f) { return f == MTLPixelFormatR16Float || f == MTLPixelFormatR32Float ? 1 : 4; }
static unsigned bpp(MTLPixelFormat f) { return f == MTLPixelFormatR16Float ? 2 : f == MTLPixelFormatRGBA16Float ? 8 : 4; }
static float store(MTLPixelFormat f, float v) { return f == MTLPixelFormatBGRA8Unorm ? q8(v) : f == MTLPixelFormatR32Float ? v : hround(v); }
static bool covered(const float *r, unsigned px, unsigned py, unsigned w, unsigned h)
{
   const float x = -1.0f + (2.0f * px + 1.0f) / w, y = 1.0f - (2.0f * py + 1.0f) / h;
   return x > r[0] && x < r[2] && y > r[1] && y < r[3];
}
/* the model: m[a][pixel][4] what attachment a holds; tex the inplace texture */
static void model(const struct fcase *c, float (*m)[W * H][4], float (*tex)[4], bool zeros)
{
   for (unsigned a = 0; a < c->natt; a++) for (unsigned p = 0; p < W * H; p++) for (unsigned ch = 0; ch < 4; ch++)
      m[a][p][ch] = ch < nch(c->fmt[a]) ? store(c->fmt[a], c->clear[a][ch]) : 0;
   for (unsigned di = 0; di < c->nd; di++) {
      const struct draw *d = &c->d[di];
      for (unsigned in = 0; in < d->inst; in++)
         for (unsigned py = 0; py < H; py++) for (unsigned px = 0; px < W; px++) {
            if (!covered(d->rect, px, py, W, H)) continue;
            const unsigned p = py * W + px;
            const float s[4] = { (px + 0.5f) * d->k[0], (py + 0.5f) * d->k[1], d->k[2] + in * d->k[3], 1 };
            float d0[4], d2 = zeros ? 0 : m[2 % 3][p][0], o[3][4]; bool wr[3] = { 0 };
            for (unsigned ch = 0; ch < 4; ch++) d0[ch] = zeros ? 0 : m[0][p][ch];
            switch (d->fn) {
            case FILL4: for (unsigned ch = 0; ch < 4; ch++) o[0][ch] = d->k[ch]; wr[0] = 1; break;
            case READ4: case READ4F: case NOATT: for (unsigned ch = 0; ch < 4; ch++) o[0][ch] = d0[ch] * 0.5f + s[ch] * 0.5f; wr[0] = 1; break;
            case READ1H: case READ1F: o[0][0] = d0[0] * 0.5f + s[0] * 0.25f + s[2]; wr[0] = 1; break;
            case FILL1: o[0][0] = d->k[0]; wr[0] = 1; break;
            case READ2: { const float bgra[4] = { d0[2], d0[1], d0[0], d0[3] };
               for (unsigned ch = 0; ch < 4; ch++) { o[0][ch] = d0[ch] * 0.5f + s[ch] * 0.5f; o[1][ch] = bgra[ch] * 0.75f + s[ch] * 0.25f; }
               wr[0] = wr[1] = 1; break; }
            case FILL2: for (unsigned ch = 0; ch < 4; ch++) { o[0][ch] = d->k[ch]; o[1][ch] = d->k[3 - ch]; } wr[0] = wr[1] = 1; break;
            case PATHBLIT: { const float mk = d2, cov = hround(hround(s[0]) * hround(d->k[2]));
               const float a[4] = { mk, fabsf(mk - 1), cov, 1 }, b[4] = { 1 - mk, mk * 0.5f, 0.25f, 1 };
               for (unsigned ch = 0; ch < 4; ch++) { o[0][ch] = a[ch]; o[1][ch] = b[ch]; }
               o[2][0] = mk + cov; wr[0] = wr[1] = wr[2] = 1; break; }
            case FILL3: { const float b[4] = { d->k[1], d->k[0], d->k[3], d->k[2] };
               for (unsigned ch = 0; ch < 4; ch++) { o[0][ch] = d->k[ch]; o[1][ch] = b[ch]; } o[2][0] = d->k[3]; wr[0] = wr[1] = wr[2] = 1; break; }
            case INPLACE: for (unsigned ch = 0; ch < 4; ch++) tex[p][ch] = d0[ch]; break;
            }
            for (unsigned a = 0; a < c->natt; a++) if (wr[a]) for (unsigned ch = 0; ch < nch(c->fmt[a]); ch++) m[a][p][ch] = store(c->fmt[a], o[a][ch]);
         }
   }
}
static float decode(MTLPixelFormat f, const uint8_t *b, unsigned ch)
{
   switch (f) {
   case MTLPixelFormatBGRA8Unorm: { static const unsigned at[4] = { 2, 1, 0, 3 }; return b[at[ch]] / 255.0f; }
   case MTLPixelFormatRGBA16Float: return (float)((const _Float16 *)b)[ch];
   case MTLPixelFormatR16Float: return (float)((const _Float16 *)b)[0];
   default: return ((const float *)b)[0];
   }
}
static id<MTLRenderPipelineState> pipeline(int fn, const struct fcase *c, NSString **err)
{
   MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
   d.vertexFunction = [lib newFunctionWithName:@"fd_vs"];
   d.fragmentFunction = [lib newFunctionWithName:@(fname[fn])];
   if (!d.vertexFunction || !d.fragmentFunction) { *err = [NSString stringWithFormat:@"no function %s", fname[fn]]; return nil; }
   for (unsigned a = 0; a < c->natt; a++) d.colorAttachments[a].pixelFormat = c->fmt[a];
   if (fn == INPLACE) d.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
   NSError *e = nil;
   id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:d error:&e];
   if (!ps) *err = [NSString stringWithFormat:@"%s: %@", fname[fn], e.localizedDescription ?: @"nil"];
   return ps;
}
static id<MTLTexture> target(MTLPixelFormat f, unsigned w, unsigned h, bool linear, __strong id<MTLBuffer> *backing, unsigned *pitch)
{
   MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:w height:h mipmapped:NO];
   td.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
   if (!linear) { td.storageMode = MTLStorageModePrivate; *backing = nil; *pitch = w * bpp(f); return [dev newTextureWithDescriptor:td]; }
   *pitch = (w * bpp(f) + 255) & ~255u;   /* 256-byte rows: aligned, so NVK draws the linear image itself */
   td.storageMode = MTLStorageModeShared;
   *backing = [dev newBufferWithLength:(NSUInteger)*pitch * h options:MTLResourceStorageModeShared];
   return [*backing newTextureWithDescriptor:td offset:0 bytesPerRow:*pitch];
}
static double run_cb(id<MTLCommandBuffer> cb)
{
   [cb commit];
   [cb waitUntilCompleted];
   const double g = cb.GPUEndTime - cb.GPUStartTime;
   return cb.status == MTLCommandBufferStatusCompleted ? (g > 0 ? g * 1e3 : 0) : -1;
}
/* one case: its pass, the reads back, the compare */
static bool run_case(const struct fcase *c, bool zeros, char *why, size_t nwhy)
{
   id<MTLRenderPipelineState> ps[NFN] = { nil };
   for (unsigned i = 0; i < c->nd; i++) {
      if (ps[c->d[i].fn]) continue;
      NSString *err = nil;
      if (!(ps[c->d[i].fn] = pipeline(c->d[i].fn, c, &err))) { snprintf(why, nwhy, "pipeline not made: %s (nothing drawn)", err.UTF8String); return false; }
   }
   id<MTLTexture> t[3]; id<MTLBuffer> back[3]; unsigned pitch[3];
   for (unsigned a = 0; a < c->natt; a++) {
      t[a] = target(c->fmt[a], W, H, (c->linear >> a) & 1, &back[a], &pitch[a]);
      if (!t[a]) { snprintf(why, nwhy, "target %u not made (nothing drawn)", a); return false; }
   }
   id<MTLTexture> wt = nil;
   bool inplace = false;
   for (unsigned i = 0; i < c->nd; i++) inplace |= c->d[i].fn == INPLACE;
   if (inplace) {
      MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float width:W height:H mipmapped:NO];
      td.usage = MTLTextureUsageShaderWrite | MTLTextureUsageShaderRead; td.storageMode = MTLStorageModePrivate;
      if (!(wt = [dev newTextureWithDescriptor:td])) { snprintf(why, nwhy, "inplace texture not made (nothing drawn)"); return false; }
   }
   MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
   for (unsigned a = 0; a < c->natt; a++) {
      rp.colorAttachments[a].texture = t[a]; rp.colorAttachments[a].loadAction = MTLLoadActionClear; rp.colorAttachments[a].storeAction = MTLStoreActionStore;
      rp.colorAttachments[a].clearColor = MTLClearColorMake(c->clear[a][0], c->clear[a][1], c->clear[a][2], c->clear[a][3]);
   }
   id<MTLCommandBuffer> cb = [queue commandBuffer];
   id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
   for (unsigned i = 0; i < c->nd; i++) {
      const struct draw *d = &c->d[i];
      [re setRenderPipelineState:ps[d->fn]];
      [re setVertexBytes:d->rect length:16 atIndex:0];
      [re setFragmentBytes:d->k length:16 atIndex:0];
      if (d->fn == INPLACE) [re setFragmentTexture:wt atIndex:0];
      [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:d->inst];
   }
   [re endEncoding];
   id<MTLBuffer> rb[4] = { nil };
   id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
   for (unsigned a = 0; a < c->natt; a++) {
      if (back[a]) continue;
      rb[a] = [dev newBufferWithLength:W * H * bpp(c->fmt[a]) options:MTLResourceStorageModeShared];
      [be copyFromTexture:t[a] sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                 toBuffer:rb[a] destinationOffset:0 destinationBytesPerRow:W * bpp(c->fmt[a]) destinationBytesPerImage:W * H * bpp(c->fmt[a])];
   }
   if (wt) {
      rb[3] = [dev newBufferWithLength:W * H * 8 options:MTLResourceStorageModeShared];
      [be copyFromTexture:wt sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                 toBuffer:rb[3] destinationOffset:0 destinationBytesPerRow:W * 8 destinationBytesPerImage:W * H * 8];
   }
   [be endEncoding];
   if (run_cb(cb) < 0) { snprintf(why, nwhy, "command buffer status %ld", (long)cb.status); return false; }
   static float m[3][W * H][4], tex[W * H][4];
   memset(tex, 0, sizeof tex);
   model(c, m, tex, zeros);
   unsigned bad = 0; char first[200] = "";
   for (unsigned a = 0; a < c->natt; a++) {
      const uint8_t *base = back[a] ? (const uint8_t *)back[a].contents : (const uint8_t *)rb[a].contents;
      const unsigned rowb = back[a] ? pitch[a] : W * bpp(c->fmt[a]);
      const float tol = c->fmt[a] == MTLPixelFormatBGRA8Unorm ? 2.5f / 255 : c->fmt[a] == MTLPixelFormatR32Float ? 1e-5f : 4e-3f;
      for (unsigned p = 0; p < W * H; p++) for (unsigned ch = 0; ch < nch(c->fmt[a]); ch++) {
         const float got = decode(c->fmt[a], base + (p / W) * rowb + (p % W) * bpp(c->fmt[a]), ch), want = m[a][p][ch];
         if (!(fabsf(got - want) <= tol * fmaxf(1.0f, fabsf(want)))) {
            if (!bad++) snprintf(first, sizeof first, "attachment %u pixel (%u,%u) channel %u: %.5f, want %.5f", a, p % W, p / W, ch, got, want);
         }
      }
   }
   if (wt) {
      const _Float16 *h = (const _Float16 *)rb[3].contents;
      for (unsigned p = 0; p < W * H; p++) for (unsigned ch = 0; ch < 4; ch++) {
         const float got = (float)h[p * 4 + ch], want = tex[p][ch];
         if (!(fabsf(got - want) <= 2.5f / 255)) { if (!bad++) snprintf(first, sizeof first, "written texture pixel (%u,%u) channel %u: %.5f, want %.5f", p % W, p / W, ch, got, want); }
      }
   }
   if (bad) { snprintf(why, nwhy, "%u values differ; first: %s", bad, first); return false; }
   snprintf(why, nwhy, "every pixel as the model (%u draws)", c->nd);
   return true;
}
static int cmpd(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }
/* a pass of n reading draws on a 512x512 BGRA8 target (full-target draws, or 64x64 ones), GPU ms, median of 5 */
static double cost(int kind, unsigned n)
{
   enum { S = 512 };
   struct fcase c = { "cost", kind == 2 ? 2 : 1, { MTLPixelFormatBGRA8Unorm, MTLPixelFormatBGRA8Unorm }, kind == 2 ? 1u : 0u, { { 0.2f, 0.4f, 0.6f, 0.8f }, { 0.5f } }, { { 0 } }, 0, true };
   NSString *err = nil;
   id<MTLRenderPipelineState> rd = pipeline(kind == 2 ? READ2 : READ4, &c, &err), fill = kind == 2 ? pipeline(FILL2, &c, &err) : nil;
   if (!rd || (kind == 2 && !fill)) { printf("cost: pipeline not made: %s\n", err.UTF8String); return -1; }
   id<MTLTexture> t[2]; id<MTLBuffer> bk[2]; unsigned pitch[2];
   for (unsigned a = 0; a < c.natt; a++) if (!(t[a] = target(c.fmt[a], S, S, (c.linear >> a) & 1, &bk[a], &pitch[a]))) return -1;
   double ms[5];
   for (int r = 0; r < 5; r++) {
      MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
      for (unsigned a = 0; a < c.natt; a++) { rp.colorAttachments[a].texture = t[a]; rp.colorAttachments[a].loadAction = MTLLoadActionClear; rp.colorAttachments[a].storeAction = MTLStoreActionStore; }
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
      const float k[4] = { 1.0f / S, 1.0f / S, 0.25f, 0 };
      if (fill) { [re setRenderPipelineState:fill]; [re setVertexBytes:FULL length:16 atIndex:0]; [re setFragmentBytes:k length:16 atIndex:0];
                  [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:1]; }
      [re setRenderPipelineState:rd];
      [re setFragmentBytes:k length:16 atIndex:0];
      for (unsigned i = 0; i < n; i++) {
         float r4[4] = { -1, -1, 1, 1 };
         if (kind == 1) { const unsigned cx = (i * 7) % 8, cy = (i * 3 + i / 8) % 8; r4[0] = -1 + cx * 0.25f; r4[1] = -1 + cy * 0.25f; r4[2] = r4[0] + 0.25f; r4[3] = r4[1] + 0.25f; }
         [re setVertexBytes:r4 length:16 atIndex:0];
         [re drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:6 instanceCount:1];
      }
      [re endEncoding];
      ms[r] = run_cb(cb);
      if (ms[r] < 0) { printf("cost: command buffer status %ld\n", (long)cb.status); return -1; }
   }
   qsort(ms, 5, sizeof ms[0], cmpd);
   return ms[2];
}

int main(int argc, char **argv)
{ @autoreleasepool {
   setvbuf(stdout, NULL, _IOLBF, 0);
   if (argc < 5) { fprintf(stderr, "usage: fetch_direct_test PLUGIN NVK.dylib METALLIB OUTDIR\n"); return 2; }
   char p[1024];
   setenv("NVMTL_PROCESS_ENV", "1", 1); setenv("NVMTL_ENABLE", "1", 1); setenv("NVMTL_ICD_LIB", argv[2], 1);
   snprintf(p, sizeof p, "%s/driver.log", argv[4]); setenv("NVMTL_LOG_PATH", p, 1);
   snprintf(p, sizeof p, "%s/aircache", argv[4]); setenv("NVMTL_AIRCACHE", p, 1);
   setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
   if (!dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)) { fprintf(stderr, "fetch_direct_test: dlopen: %s\n", dlerror()); return 2; }
   int64_t c0[4], c1[4];
   counters(c0);
   io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NVAccel"));
   dev = ((id(*)(id, SEL, io_service_t))objc_msgSend)([objc_lookUpClass("NVMTLDevice") alloc], sel_registerName("initWithAcceleratorPort:"), svc);
   IOObjectRelease(svc);
   if (!dev) { fprintf(stderr, "fetch_direct_test: no device\n"); return 2; }
   NSError *e = nil;
   lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(argv[3])] error:&e];
   queue = [dev newCommandQueue];
   if (!lib || !queue) { fprintf(stderr, "fetch_direct_test: no library (%s) or queue\n", e.localizedDescription.UTF8String ?: "-"); return 2; }
   const char *ex = getenv("FD_EXPECT"); const bool zeros = ex && !strcmp(ex, "zeros");
   printf("device %s; NVMTL_AIR_NIR=%s NVMTL_NO_FBFETCH=%s NVMTL_FETCH_DIRECT=%s NVMTL_FETCH_COPY=%s; expecting %s\n", dev.name.UTF8String,
          getenv("NVMTL_AIR_NIR") ?: "unset", getenv("NVMTL_NO_FBFETCH") ?: "unset", getenv("NVMTL_FETCH_DIRECT") ?: "unset",
          getenv("NVMTL_FETCH_COPY") ?: "unset", zeros ? "3.0.48's zeros (each reading case FAILS against the model)" : "the model");
   const char *only = getenv("FD_CASES");
   for (unsigned i = 0; i < NCASE; i++) {
      if (only && !strstr(only, cases[i].name)) continue;
      char why[400];
      const bool ok = run_case(&cases[i], false, why, sizeof why);
      bool as_expected = ok;
      if (zeros && cases[i].reads_present) {   /* 3.0.48: the case must fail, and match the zeros model */
         char why0[400];
         const bool z = run_case(&cases[i], true, why0, sizeof why0);
         as_expected = !ok && z;
         printf("%-11s %s  against the model: %s; against zeros: %s\n", cases[i].name, as_expected ? "FAILS as expected" : "NOT AS EXPECTED", why, why0);
      } else
         printf("%-11s %s  %s\n", cases[i].name, ok ? "PASS" : "FAIL", why);
      as_expected ? npass++ : nfail++;
   }
   if (getenv("FD_COST")) {
      const double z = cost(0, 0), a = cost(0, 200), b = cost(1, 200), m = cost(2, 200), m0 = cost(2, 0);
      printf("cost (GPU ms, median of 5): empty pass %.3f; 200 full-target reading draws %.3f; 200 64x64 reading draws %.3f; mixed linear+tiled pass: fill alone %.3f, fill + 200 full-target reads %.3f\n", z, a, b, m0, m);
   }
   counters(c1);
   const bool rose = memcmp(c0, c1, sizeof c0) != 0;
   printf("counters %lld %lld %lld %lld -> %lld %lld %lld %lld%s\n", c0[0], c0[1], c0[2], c0[3], c1[0], c1[1], c1[2], c1[3], rose ? "  ROSE" : "");
   printf("pass %d fail %d\n", npass, nfail);
   return (nfail || rose) ? 1 : 0;
} }
