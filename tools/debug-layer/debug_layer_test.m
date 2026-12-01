// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// debug_layer_test PLUGIN NVK.dylib METALLIB OUTDIR: what Metal's debug layer (MTL_DEBUG_LAYER=1) needs from the device,
// checked on a development build of the plugin (opened here, its NVMTLDevice made over the NVAccel service as
// plugin_run.m does; nothing installed is loaded). The plugin answers that plan-1 found wrong:
//   features   -featureQueries is an object (it was nil: the layer failed every feature check), and its answer for
//              BC texture compression is the device's own supportsBCTextureCompression
//   texbuf     the device wrapped in MTLDebugDevice makes a texture from a buffer (with nil feature queries the layer
//              aborted the process there)
//   numfaces   a 2D texture's numFaces is 1, a cube's 6 (it was 0: every copy to or from slice 0 was "slice(0) must be
//              < (0)"), and a copy into slice 0 through the layer is not reported
//   textypes   the reflection's textureType of a 2D, 2D array, 3D, cube, cube array, 2D multisample, texture buffer, 1D
//              and 1D array argument (dl_types.metal) is that type (each but 2D and cube was 2D); on the road (unset
//              NVMTL_AIR_NIR) the frontend's reflection, with NVMTL_AIR_NIR=0 the translator's
//   commit     a committed command buffer answers isCommitted (it answered NO: "waitUntilCompleted on uncommitted
//              command buffer" after every commit)
// One line per check, "pass N fail M" at the end; exit 1 when one fails. Its debug-layer messages go to stderr.
// Build: clang -fobjc-arc -framework Foundation -framework Metal -framework IOKit -o debug_layer_test debug_layer_test.m
// (tools/debug-layer/run.sh compiles dl_types.metal and runs it on both roads).
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <sys/sysctl.h>

static int pass, fail;
static void check(const char *name, bool ok, const char *fmt, ...)
{
   char b[512];
   va_list a;
   va_start(a, fmt);
   vsnprintf(b, sizeof b, fmt, a);
   va_end(a);
   printf("%-10s %s  %s\n", name, ok ? "PASS" : "FAIL", b);
   ok ? pass++ : fail++;
}
static void counters(int64_t *v)
{
   const char *n[4] = { "debug.nvrm_xid_count", "debug.nvrm_chan_recovered", "debug.nvrm_chan_gave_up", "debug.nvrm_chan_dropped" };
   for (int i = 0; i < 4; i++) { uint64_t raw = 0; size_t l = sizeof raw; v[i] = sysctlbyname(n[i], &raw, &l, NULL, 0) ? -1 : (l == 4 ? (int64_t)(int32_t)raw : (int64_t)raw); }
}

int main(int argc, char **argv)
{ @autoreleasepool {
   setvbuf(stdout, NULL, _IOLBF, 0);
   if (argc < 5) { fprintf(stderr, "usage: debug_layer_test PLUGIN NVK.dylib METALLIB OUTDIR\n"); return 2; }
   char p[1024];
   setenv("NVMTL_PROCESS_ENV", "1", 1); setenv("NVMTL_ENABLE", "1", 1); setenv("NVMTL_ICD_LIB", argv[2], 1);
   snprintf(p, sizeof p, "%s/driver.log", argv[4]); setenv("NVMTL_LOG_PATH", p, 1);
   snprintf(p, sizeof p, "%s/aircache", argv[4]); setenv("NVMTL_AIRCACHE", p, 1);
   setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
   if (!dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)) { fprintf(stderr, "debug_layer_test: dlopen: %s\n", dlerror()); return 2; }
   int64_t c0[4], c1[4];
   counters(c0);
   io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NVAccel"));
   id<MTLDevice> base = ((id(*)(id, SEL, io_service_t))objc_msgSend)([objc_lookUpClass("NVMTLDevice") alloc], sel_registerName("initWithAcceleratorPort:"), svc);
   IOObjectRelease(svc);
   if (!base) { fprintf(stderr, "debug_layer_test: no device\n"); return 2; }
   printf("device %s, NVMTL_AIR_NIR=%s\n", base.name.UTF8String, getenv("NVMTL_AIR_NIR") ?: "unset");

   /* features */
   id q = ((id(*)(id, SEL))objc_msgSend)(base, sel_registerName("featureQueries"));
   SEL nf = sel_registerName("nameForFeature:"), sf = sel_registerName("supportForFeature:");
   long bc = -1;
   for (long f = 0; q && [q respondsToSelector:nf] && f < 400; f++) {
      id n = ((id(*)(id, SEL, long))objc_msgSend)(q, nf, f);
      if ([[n description] isEqualToString:@"BC-format texture compression"]) { bc = f; break; }
   }
   const BOOL qbc = bc >= 0 && [q respondsToSelector:sf] && ((BOOL(*)(id, SEL, long))objc_msgSend)(q, sf, bc);
   check("features", q && bc >= 0 && qbc == base.supportsBCTextureCompression, "featureQueries %s, BC compression (feature %ld) %d, the device's own %d",
         q ? object_getClassName(q) : "nil", bc, qbc, base.supportsBCTextureCompression);

   /* the device behind Metal's debug layer */
   id<MTLDevice> dev = ((id(*)(id, SEL, id, id))objc_msgSend)([objc_lookUpClass("MTLDebugDevice") alloc], sel_registerName("initWithBaseObject:parent:"), base, nil);
   if (!dev) { fprintf(stderr, "debug_layer_test: MTLDebugDevice did not wrap the device\n"); return 2; }

   /* texbuf (a nil featureQueries aborts the process here) */
   id<MTLBuffer> b = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];
   MTLTextureDescriptor *td = [MTLTextureDescriptor textureBufferDescriptorWithPixelFormat:MTLPixelFormatR32Float width:256
                                 resourceOptions:MTLResourceStorageModeShared usage:MTLTextureUsageShaderRead];
   id<MTLTexture> tb = [b newTextureWithDescriptor:td offset:0 bytesPerRow:1024];
   check("texbuf", tb != nil, "a texture buffer through the debug layer: %s", tb ? object_getClassName(tb) : "nil");

   /* numfaces */
   MTLTextureDescriptor *d2 = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
   d2.storageMode = MTLStorageModePrivate;
   id<MTLTexture> t2 = [base newTextureWithDescriptor:d2];
   MTLTextureDescriptor *dc = [MTLTextureDescriptor textureCubeDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm size:16 mipmapped:NO];
   dc.storageMode = MTLStorageModePrivate;
   id<MTLTexture> tc = [base newTextureWithDescriptor:dc];
   SEL nfc = sel_registerName("numFaces");
   const unsigned long f2 = [(id)t2 respondsToSelector:nfc] ? ((unsigned long(*)(id, SEL))objc_msgSend)(t2, nfc) : 0;
   const unsigned long fc = [(id)tc respondsToSelector:nfc] ? ((unsigned long(*)(id, SEL))objc_msgSend)(tc, nfc) : 0;
   check("numfaces", f2 == 1 && fc == 6, "2D %lu, cube %lu", f2, fc);
   {
      id<MTLTexture> dt = [dev newTextureWithDescriptor:d2];
      id<MTLBuffer> src = [dev newBufferWithLength:16 * 16 * 4 options:MTLResourceStorageModeShared];
      memset(src.contents, 0x7f, 16 * 16 * 4);
      id<MTLCommandQueue> cq = [dev newCommandQueue];
      id<MTLCommandBuffer> cb = [cq commandBuffer];
      id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
      [be copyFromBuffer:src sourceOffset:0 sourceBytesPerRow:64 sourceBytesPerImage:1024 sourceSize:MTLSizeMake(16, 16, 1)
               toTexture:dt destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
      [be endEncoding];
      [cb commit];
      [cb waitUntilCompleted];
      check("copy", cb.status == MTLCommandBufferStatusCompleted, "a buffer-to-texture copy into slice 0 through the layer: status %ld (its messages, if any, on stderr)", (long)cb.status);
   }

   /* textypes */
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(argv[3])] error:&e];
   id<MTLFunction> fn = [lib newFunctionWithName:@"dl_types"];
   MTLComputePipelineReflection *refl = nil;
   id<MTLComputePipelineState> ps = fn ? [dev newComputePipelineStateWithFunction:fn options:MTLPipelineOptionBindingInfo | MTLPipelineOptionBufferTypeInfo reflection:&refl error:&e] : nil;
   static const MTLTextureType want[9] = { MTLTextureType2D, MTLTextureType2DArray, MTLTextureType3D, MTLTextureTypeCube, MTLTextureTypeCubeArray,
                                           MTLTextureType2DMultisample, MTLTextureTypeTextureBuffer, MTLTextureType1D, MTLTextureType1DArray };
   char got[256] = ""; int bad = 0, seen = 0;
   for (id<MTLBinding> a in refl.bindings) {
      if (a.type != MTLBindingTypeTexture || a.index >= 9) continue;
      const MTLTextureType t = ((id<MTLTextureBinding>)a).textureType;
      seen++;
      bad += t != want[a.index];
      snprintf(got + strlen(got), sizeof got - strlen(got), " %lu:%lu%s", (unsigned long)a.index, (unsigned long)t, t != want[a.index] ? "!" : "");
   }
   check("textypes", ps && seen == 9 && !bad, "%d texture arguments, %d of another type (index:type, ! wrong):%s%s%s", seen, bad, got,
         ps ? "" : " - no pipeline: ", ps ? "" : (e.localizedDescription.UTF8String ?: (fn ? "?" : lib ? "no function" : "no library")));
   /* commit */
   {
      id<MTLCommandQueue> cq = [base newCommandQueue];
      id<MTLCommandBuffer> cb = [cq commandBuffer];
      SEL ic = sel_registerName("isCommitted");
      const BOOL before = [(id)cb respondsToSelector:ic] && ((BOOL(*)(id, SEL))objc_msgSend)(cb, ic);
      [cb commit];
      const BOOL after = [(id)cb respondsToSelector:ic] && ((BOOL(*)(id, SEL))objc_msgSend)(cb, ic);
      [cb waitUntilCompleted];
      check("commit", !before && after, "isCommitted before commit %d, after %d", before, after);
   }
   counters(c1);
   bool rose = false;
   for (int i = 0; i < 4; i++) rose |= c0[i] != c1[i];
   check("counters", !rose, "NVRM fault counters %s", rose ? "ROSE" : "unchanged");
   printf("pass %d fail %d\n", pass, fail);
   return fail ? 1 : 0;
} }
