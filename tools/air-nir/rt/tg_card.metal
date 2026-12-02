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

/* Round 28: MPS's Winograd shapes made without constants. tg_fcsel picks its helper by a function constant (MPS's
 * isHalf): made without one, the translator types the AIR unfolded, both helpers, float and half: raw, uint[2048]; its
 * helper loads a vector of its element through the pointer (the vector-load rule). tg_merge's helper walks a pointer
 * that a loop's phi merges from an element pointer and a pair pointer (the translator's vector/scalar pointer merge
 * rewrites the pointer's GEPs and vector loads into halves: half[512]). Until round 27 the frontend refused both
 * pipelines without lengths (the SPIR-V road made them). */
constant bool tg_fc_half [[function_constant(1)]];

template <typename T, typename T4>
static void tg_vec_body(threadgroup void *mem, device float *out, constant tg_params &p, uint lid, uint gid)
{
   threadgroup T *s = (threadgroup T *)mem;
   s[lid] = T(float(gid % 13) * 0.5f + 1.0f);
   s[lid + 64] = T(float(gid % 7) - 3.0f);
   threadgroup_barrier(mem_flags::mem_threadgroup);
   const T4 v = *(threadgroup T4 *)(s + 4 * ((lid >> 2) & 15));   /* a vector load through an element pointer */
   const T a = s[(lid + 5) & 63];
   if (gid < p.n)
      out[gid] = float(a) + float(v.x) * 0.5f + float(v.y) * 0.25f + float(v.z) * 0.125f + float(v.w) * 0.0625f;
}

kernel void tg_fcsel(device float *out [[buffer(0)]], constant tg_params &p [[buffer(1)]],
                     threadgroup void *mem [[threadgroup(0)]],
                     uint lid [[thread_index_in_threadgroup]], uint gid [[thread_position_in_grid]])
{
   if (tg_fc_half)   /* made without constants: the plugin reads an unset constant as 0 */
      tg_vec_body<half, half4>(mem, out, p, lid, gid);
   else
      tg_vec_body<float, float4>(mem, out, p, lid, gid);
}

template <typename T, typename T2, typename T4>
static void tg_merge_body(threadgroup void *mem, device float *out, constant tg_params &p, uint lid, uint gid)
{
   threadgroup T *s = (threadgroup T *)mem;
   s[lid] = T(float(gid % 13) * 0.5f + 1.0f);
   s[lid + 64] = T(float(gid % 7) - 3.0f);
   threadgroup_barrier(mem_flags::mem_threadgroup);
   threadgroup T2 *q = (threadgroup T2 *)(s + (lid & 7) * 8);
   float acc = 0.0f;
   for (uint i = 0; i < p.mode; i++) {
      const T4 w = *(threadgroup T4 *)(s + 4 * ((lid + i) & 15));
      const T2 h = *q;
      acc += float(w.x) + float(w.y) * 0.5f + float(w.z) * 0.25f + float(w.w) * 0.125f + float(h.x) - float(h.y) * 0.75f;
      q += 1;
   }
   if (gid < p.n)
      out[gid] = acc;
}

kernel void tg_merge(device float *out [[buffer(0)]], constant tg_params &p [[buffer(1)]],
                     threadgroup void *mem [[threadgroup(0)]],
                     uint lid [[thread_index_in_threadgroup]], uint gid [[thread_position_in_grid]])
{
   tg_merge_body<half, half2, half4>(mem, out, p, lid, gid);
}
