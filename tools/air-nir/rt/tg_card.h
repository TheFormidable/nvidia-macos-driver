// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// tg_card.h (round 24): rt_test.m's tgcard mode, tg_card.metal's kernels with setThreadgroupMemoryLength: (MPS's
// Winograd shape: a void threadgroup pointer). Each case is dispatched with 4096 bytes of threadgroup memory at index 0,
// its output checked against the CPU's and written to OUTDIR/<case>.bin. The road its threadgroup-memory variant took is
// in driver.log ("compute pixel sampler variant built: <kernel> (AIR to NIR|SPIR-V)").
// Round 25: the -nolen cases dispatch the pipeline made without lengths, with no setThreadgroupMemoryLength: (the
// translator's default typing of the void pointer, 8192 bytes here, which the frontend now derives from the AIR where it
// decides it); the line also gives the pipeline's maxTotalThreadsPerThreadgroup and staticThreadgroupMemoryLength, for
// the two roads' lines to be compared.
// Round 28: tg_fcsel and tg_merge (MPS's shapes made without constants: a helper picked by a function constant, a
// loop's phi merging an element pointer and a pair pointer); their -nolen cases must take the road when it is on
// (until round 27 the frontend refused their pipelines without lengths: they took the SPIR-V road).
struct tg_case { const char *name, *kernel; uint32_t mode, nolen, body, must_road; };
static const struct tg_case tg_cases[] = {
   { "tg-mixed-float", "tg_mixed", 0, 0, 0, 0 },
   { "tg-mixed-half", "tg_mixed", 1, 0, 0, 0 },
   { "tg-half", "tg_half", 1, 0, 0, 0 },
   { "tg-mixed-float-nolen", "tg_mixed", 0, 1, 0, 0 },
   { "tg-half-nolen", "tg_half", 1, 1, 0, 0 },
   { "k28-fcsel", "tg_fcsel", 0, 0, 1, 0 },
   { "k28-fcsel-nolen", "tg_fcsel", 0, 1, 1, 1 },
   { "k28-merge", "tg_merge", 4, 0, 2, 0 },
   { "k28-merge-nolen", "tg_merge", 4, 1, 2, 1 },
};

static float
tg_half_round(float f)
{
   return (float)(__fp16)f;
}

static int
tgcard(const char *path, const int64_t *c0)
{
   NSError *e = nil;
   id<MTLLibrary> lib = [dev newLibraryWithURL:[NSURL fileURLWithPath:@(path)] error:&e];
   if (!lib) {
      printf("tgcard: library not made: %s\n", e.localizedDescription.UTF8String ?: "");
      return 1;
   }
   const uint32_t n = 1024;
   int failed = 0;
   for (unsigned c = 0; c < sizeof tg_cases / sizeof *tg_cases; c++) {
      const struct tg_case *k = &tg_cases[c];
      id<MTLFunction> fn = [lib newFunctionWithName:@(k->kernel)];
      e = nil;
      id<MTLComputePipelineState> ps = fn ? [dev newComputePipelineStateWithFunction:fn error:&e] : nil;
      if (!ps) {
         printf("%-16s FAIL  pipeline not made: %s\n", k->name, e.localizedDescription.UTF8String ?: "(no function)");
         failed++;
         continue;
      }
      const uint32_t params[4] = { n, k->mode, 0, 0 };
      id<MTLBuffer> out = [dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared];
      memset(out.contents, 0xcd, n * 4);
      id<MTLCommandBuffer> cb = [queue commandBuffer];
      id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
      if (!ce) {
         printf("%-16s FAIL  no compute encoder\n", k->name);
         failed++;
         continue;
      }
      [ce setComputePipelineState:ps];
      [ce setBuffer:out offset:0 atIndex:0];
      [ce setBytes:params length:sizeof params atIndex:1];
      if (!k->nolen)
         [ce setThreadgroupMemoryLength:4096 atIndex:0];
      [ce dispatchThreads:MTLSizeMake(n, 1, 1) threadsPerThreadgroup:MTLSizeMake(64, 1, 1)];
      [ce endEncoding];
      [cb commit];
      const bool done = wait_cb(cb);
      if (counters_rose(c0))
         return 1;
      if (!done) {
         printf("%-16s FAIL  the dispatch did not complete in 2 s (status %ld) - no more GPU work\n", k->name, (long)cb.status);
         return 1;
      }
      char bin[1200];
      snprintf(bin, sizeof bin, "%s/%s.bin", getenv("TMPDIR") ?: ".", k->name);
      FILE *f = fopen(bin, "wb");
      if (f) {
         fwrite(out.contents, 1, n * 4, f);
         fclose(f);
      }
      /* the reference: thread gid of group g wrote s[lid] and s[lid + 64]; v is the pair at element pair (lid >> 1) & 31 */
      const float *got = out.contents;
      int bad = 0;
      for (uint32_t gid = 0; gid < n; gid++) {
         const uint32_t lid = gid & 63, g0 = gid & ~63u;
         float s[128];
         for (uint32_t l = 0; l < 64; l++) {
            s[l] = (float)((g0 + l) % 13) * 0.5f + 1.0f;
            s[l + 64] = (float)((g0 + l) % 7) - 3.0f;
            if (k->mode) {
               s[l] = tg_half_round(s[l]);
               s[l + 64] = tg_half_round(s[l + 64]);
            }
         }
         float want;
         if (k->body == 1) {   /* tg_vec_body<float, float4>: made without constants, the float helper */
            const uint32_t q = (lid >> 2) & 15;
            want = s[(lid + 5) & 63] + s[4 * q] * 0.5f + s[4 * q + 1] * 0.25f + s[4 * q + 2] * 0.125f + s[4 * q + 3] * 0.0625f;
         } else if (k->body == 2) {   /* tg_merge_body<half, half2, half4>, k->mode iterations */
            for (uint32_t l = 0; l < 128; l++)
               s[l] = tg_half_round(s[l]);
            want = 0.0f;
            for (uint32_t i = 0; i < k->mode; i++) {
               const uint32_t w = 4 * ((lid + i) & 15), h = (lid & 7) * 8 + 2 * i;
               want += s[w] + s[w + 1] * 0.5f + s[w + 2] * 0.25f + s[w + 3] * 0.125f + s[h] - s[h + 1] * 0.75f;
            }
         } else {
            const uint32_t pi = (lid >> 1) & 31;
            const float vx = s[2 * pi], vy = s[2 * pi + 1];
            const float a = s[(lid + 5) & 63], b = s[64 + ((lid * 3) & 63)];
            want = a + b * 2.0f + vx * 0.25f + vy * 0.125f;
         }
         if (fabsf(got[gid] - want) > (k->body ? 1e-4f : 1e-5f) * fmaxf(1.0f, fabsf(want)) && bad++ < 4)
            printf("  %s: thread %u: %g, the reference %g\n", k->name, gid, got[gid], want);
      }
      /* round 28: a case that must take the road with the road on */
      const char *ev = getenv("NVMTL_AIR_NIR");
      const bool road_off = ev && !strcmp(ev, "0");
      const bool wrong_road = k->must_road && !road_off && strcmp(road_of(ps), "nir");
      if (wrong_road)
         printf("  %s: the pipeline without lengths took the %s road (the road must make it)\n", k->name, road_of(ps));
      bad += wrong_road;
      printf("%-16s %s  pipeline road %s  max threads %lu static tg %lu\n", k->name, bad ? "FAIL" : "PASS", road_of(ps),
             (unsigned long)ps.maxTotalThreadsPerThreadgroup, (unsigned long)ps.staticThreadgroupMemoryLength);
      failed += bad != 0;
      [out release];
      [ps release];
      [fn release];
   }
   printf("tgcard: %d case(s) failed\n", failed);
   return failed ? 1 : 0;
}
