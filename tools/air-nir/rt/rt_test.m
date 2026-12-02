// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// rt_test.m (round 24): Metal ray queries through the plugin's compute path, without installing it, as plugin_run.m opens
// the plugin (a development build in a bundle folder of its own, NVMTL_ICD_LIB the NVK named, caches and log in OUTDIR).
//
// usage: rt_test PLUGIN NVK.dylib OUTDIR make METALLIB ENTRY...
//          the library, each function and its compute pipeline state: the road it took (nir, spirv, none) and the
//          plugin's error; nothing is dispatched (the census of the functions with an acceleration structure)
//        rt_test PLUGIN NVK.dylib OUTDIR reflect METALLIB ENTRY...
//          each function's compute pipeline with its argument information: every binding (name, type, index, access,
//          used), for comparing the road's reflection with the translator's (NVMTL_AIR_NIR=0)
//        rt_test PLUGIN NVK.dylib OUTDIR tgcard METALLIB
//          tg_card.h: MPS's Winograd shape (a void threadgroup pointer) with setThreadgroupMemoryLength:
//        rt_test PLUGIN NVK.dylib OUTDIR card METALLIB
//          the card test (rt_card.metal): two triangle structures, an instance structure of three instances over them
//          (rotated, scaled, translated, masked, with user IDs), rays from a grid; each ray's result (distance,
//          instance and primitive IDs, user instance ID, barycentrics, front face, type) checked against the CPU's
//          reference; round 27: rt_prim over structure B bound itself (a primitive structure, no instancing and no
//          intersection function table, MetalAbyss's rayOracle shape). Exit 0 when it passes.
// NVMTL_AIR_NIR picks the road (unset: AIR to NIR first; 0: the SPIR-V road only). NVRM's four fault counters are read
// before and after; a rise stops the program (exit 3). Every command buffer is waited for at most 2 s.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/message.h>
#import <objc/runtime.h>
#include <dlfcn.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static Ivar road_ivar;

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

static bool
counters_rose(const int64_t *c0)
{
   int64_t c1[NCOUNTERS];
   read_counters(c1);
   bool rose = false;
   for (unsigned i = 0; i < NCOUNTERS; i++)
      rose |= c1[i] != c0[i];
   printf("counters:");
   for (unsigned i = 0; i < NCOUNTERS; i++)
      printf(" %s=%lld", counter_names[i] + 6, (long long)c1[i]);
   printf("%s\n", rose ? "  ROSE - no more GPU work" : "");
   fflush(stdout);
   return rose;
}

static const char *
road_of(id<MTLComputePipelineState> ps)
{
   if (!ps)
      return "none";
   if (!road_ivar)
      return "spirv";
   return *((const uint8_t *)(__bridge void *)ps + ivar_getOffset(road_ivar)) == 1 ? "nir" : "spirv";
}

static bool
wait_cb(id<MTLCommandBuffer> cb)
{
   const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
   while (cb.status < MTLCommandBufferStatusCompleted) {
      if (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0 > 2000000000ull)
         return false;
      usleep(200);
   }
   return cb.status == MTLCommandBufferStatusCompleted;
}

/* ---- make: the census ------------------------------------------------------------------------------------------- */

static int
make(const char *path, int n, char **entries)
{
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   if (!lib) {
      printf("library %s: NOT MADE: %s\n", path, e.localizedDescription.UTF8String ?: "(no error)");
      return 1;
   }
   int made = 0;
   for (int i = 0; i < n; i++) {
      id<MTLFunction> fn = [lib newFunctionWithName:@(entries[i])];
      if (!fn) {
         printf("%s\tfunction NOT MADE\n", entries[i]);
         continue;
      }
      e = nil;
      id<MTLComputePipelineState> ps = [dev newComputePipelineStateWithFunction:fn error:&e];
      printf("%s\tpipeline %s\troad %s\t%s\n", entries[i], ps ? "made" : "NOT MADE", road_of(ps),
             e ? e.localizedDescription.UTF8String : "");
      made += ps != nil;
      [ps release];
      [fn release];
   }
   [lib release];
   return made == n ? 0 : 1;
}

/* ---- reflect: what newComputePipelineState gives the application ---------------------------------------------- */

/* each function's compute pipeline made with its argument information: every binding's name, type, index, access and
 * whether it is used, one line each (the two roads' lines are compared by the caller) */
static int
reflect_args(const char *path, int n, char **entries)
{
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   if (!lib) {
      printf("library %s: NOT MADE: %s\n", path, e.localizedDescription.UTF8String ?: "(no error)");
      return 1;
   }
   int made = 0;
   for (int i = 0; i < n; i++) {
      id<MTLFunction> fn = [lib newFunctionWithName:@(entries[i])];
      if (!fn) {
         printf("%s\tfunction NOT MADE\n", entries[i]);
         continue;
      }
      MTLComputePipelineReflection *refl = nil;
      e = nil;
      id<MTLComputePipelineState> ps = [dev newComputePipelineStateWithFunction:fn
                                                                         options:MTLPipelineOptionBindingInfo
                                                                      reflection:&refl
                                                                           error:&e];
      if (!ps) {
         printf("%s\tpipeline NOT MADE: %s\n", entries[i], e.localizedDescription.UTF8String ?: "");
         continue;
      }
      made++;
      for (id<MTLBinding> b in refl.bindings)
         printf("%s\tbinding %s type %ld index %lu access %ld used %d\n", entries[i], b.name.UTF8String ?: "?", (long)b.type,
                (unsigned long)b.index, (long)b.access, (int)b.used);
      [ps release];
      [fn release];
   }
   [lib release];
   return made == n ? 0 : 1;
}

/* ---- card ------------------------------------------------------------------------------------------------------- */

#include "rt_card.h"
#include "tg_card.h"

@protocol PluginDevice <MTLDevice>
- (instancetype)initWithAcceleratorPort:(mach_port_t)port;
@end

int
main(int argc, char **argv)
{
   if (argc < 6) {
      fprintf(stderr, "usage: rt_test PLUGIN NVK.dylib OUTDIR make METALLIB ENTRY... | card METALLIB | tgcard METALLIB\n");
      return 2;
   }
   const char *out_dir = argv[3];
   char p[1024];
   setenv("NVMTL_PROCESS_ENV", "1", 1);
   setenv("NVMTL_ENABLE", "1", 1);
   setenv("NVMTL_ICD_LIB", argv[2], 1);
   snprintf(p, sizeof p, "%s/driver.log", out_dir);
   setenv("NVMTL_LOG_PATH", p, 1);
   snprintf(p, sizeof p, "%s/aircache", out_dir);
   setenv("NVMTL_AIRCACHE", p, 1);
   setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
   setenv("TMPDIR", out_dir, 1);
   if (objc_lookUpClass("NVMTLDevice")) {
      fprintf(stderr, "rt_test: a Metal plugin is already loaded in this process\n");
      return 2;
   }
   if (!dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)) {
      fprintf(stderr, "rt_test: dlopen %s: %s\n", argv[1], dlerror());
      return 2;
   }
   Class cls = objc_lookUpClass("NVMTLDevice");
   Class pscls = objc_lookUpClass("NVMTLComputePipelineState");
   road_ivar = pscls ? class_getInstanceVariable(pscls, "_road") : NULL;
   if (!cls) {
      fprintf(stderr, "rt_test: %s has no NVMTLDevice\n", argv[1]);
      return 2;
   }
   io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NVAccel"));
   if (!svc) {
      fprintf(stderr, "rt_test: no NVAccel service\n");
      return 2;
   }
   int64_t c0[NCOUNTERS];
   read_counters(c0);
   dev = [(id<PluginDevice>)[cls alloc] initWithAcceleratorPort:svc];
   IOObjectRelease(svc);
   if (!dev) {
      fprintf(stderr, "rt_test: the plugin made no device\n");
      return 2;
   }
   queue = [dev newCommandQueue];
   printf("device %s, NVMTL_AIR_NIR=%s, ray tracing %s\n", dev.name.UTF8String, getenv("NVMTL_AIR_NIR") ?: "unset",
          dev.supportsRaytracing ? "yes" : "no");
   int rc;
   if (!strcmp(argv[4], "make"))
      rc = make(argv[5], argc - 6, argv + 6);
   else if (!strcmp(argv[4], "card"))
      rc = card(argv[5], c0);
   else if (!strcmp(argv[4], "tgcard"))
      rc = tgcard(argv[5], c0);
   else if (!strcmp(argv[4], "reflect"))
      rc = reflect_args(argv[5], argc - 6, argv + 6);
   else {
      fprintf(stderr, "rt_test: no mode %s\n", argv[4]);
      return 2;
   }
   if (counters_rose(c0))
      return 3;
   return rc;
}
