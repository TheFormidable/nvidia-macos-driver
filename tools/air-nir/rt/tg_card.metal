// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// tg_card.metal (round 24): MPS's Winograd shape, a void threadgroup pointer whose element type only its helpers say.
// tg_mixed hands it to a helper that reads it as float (scalars and float2 pairs) or to one that reads it as half,
// chosen by the dispatch's mode (the translator types such a pointer raw, uint[2048]); tg_half only as half (typed
// half[512]). Both run with setThreadgroupMemoryLength: and their outputs are checked against the CPU's.
#include <metal_stdlib>
using namespace metal;

struct tg_params { uint n, mode, pad0, pad1; };

template <typename T, typename T2>
static void tg_body(threadgroup void *mem, device float *out, constant tg_params &p, uint lid, uint gid)
{
   threadgroup T *s = (threadgroup T *)mem;
   s[lid] = T(float(gid % 13) * 0.5f + 1.0f);
   s[lid + 64] = T(float(gid % 7) - 3.0f);
   threadgroup_barrier(mem_flags::mem_threadgroup);
   threadgroup T2 *pairs = (threadgroup T2 *)mem;
   const T2 v = pairs[(lid >> 1) & 31];
   const T a = s[(lid + 5) & 63], b = s[64 + ((lid * 3) & 63)];
   if (gid < p.n)
      out[gid] = float(a) + float(b) * 2.0f + float(v.x) * 0.25f + float(v.y) * 0.125f;
}

kernel void tg_mixed(device float *out [[buffer(0)]], constant tg_params &p [[buffer(1)]],
                     threadgroup void *mem [[threadgroup(0)]],
                     uint lid [[thread_index_in_threadgroup]], uint gid [[thread_position_in_grid]])
{
   if (p.mode)
      tg_body<half, half2>(mem, out, p, lid, gid);
   else
      tg_body<float, float2>(mem, out, p, lid, gid);
}

kernel void tg_half(device float *out [[buffer(0)]], constant tg_params &p [[buffer(1)]],
                    threadgroup void *mem [[threadgroup(0)]],
                    uint lid [[thread_index_in_threadgroup]], uint gid [[thread_position_in_grid]])
{
   tg_body<half, half2>(mem, out, p, lid, gid);
}
