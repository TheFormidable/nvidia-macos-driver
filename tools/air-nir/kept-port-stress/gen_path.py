# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept-port-stress/gen_path.py (round 23, piece 4; GEN= for run_fc.sh): RenderBox's path vertex stages, as fragments. A
# buffer of segments (int count, float recip_n, packed_float2 p1, p2, p3: its air.struct_type_info's first member a
# scalar) that a helper reads both as segments and as float2 pairs (raw: two GEP source types, ir/raw_buffer.rs), a
# binary search over it through a pointer phi and its select recurrence (raw_only_induction_phi), the reading picked
# by a bit of a state a function constant gives (prune_constant_cfg drops the other once the helper is spliced) or by
# a stage input (both stay). The translator keeps the segments where the search survives (its middle's offset is data)
# and not where only the float2 reading does. Refused by the port: segments read only as segments (not raw: a typed
# cursor), a layout whose first member is an array of uint (its raw chains may walk the layout's own structure: not
# read), and a state bit read through a left shift (forward_eval does not fold it, so no reading is claimed dropped).
# The float2 reading's index is a stage input (no data): where the state drops the search, the segments are not kept.
import os
H = '''#include <metal_stdlib>
using namespace metal;
constant uint pt_st [[function_constant(0)]];
struct Seg { int count; float recip_n; packed_float2 p1; packed_float2 p2; packed_float2 p3; };
struct ArrSeg { uint data[4]; float x; };
struct VOut { float4 pos [[position]]; float2 uv; };
%s
fragment float4 %s(VOut in [[stage_in]], constant uint4 *w [[buffer(0)]], device const Seg *segs [[buffer(1)]],
                   device const ArrSeg *arr [[buffer(2)]])
{
   const int key = int(w[0].x & 255u);
%s
}
'''
SEARCH = '''__attribute__((noinline)) static float2 pt_search(uint state, device const Seg *s, int key, float2 uv%s)
{
   if (%s) {
      device const float2 *f = (device const float2 *)s;
      const int j = int(uv.x * 4.0);
      const float2 a = f[j + 1], b = f[j + 2];
      return a + b;
   }
   if (s->count <= key)
      return float2(0);
   int n = s[0].count;
   device const Seg *p = s + 1;
   while (n > 1) {
      const int half_n = n >> 1;
      device const Seg *q = p + half_n;
      const bool left = q->count > key;
      p = left ? p : q;
      n = left ? half_n : n - half_n;
   }
   return float2(p->p1) + float2(p[-1].p3) * p->recip_n;
}'''
bodies = {
    'pt_state': (SEARCH % ('', 'state & 64u'), '   return float4(pt_search(pt_st, segs, key, in.uv), 0, 1);'),
    'pt_bottom': (SEARCH % ('', 'uv.x > 0.5'), '   return float4(pt_search(pt_st, segs, key, in.uv), 0, 1);'),
    'pt_shl': (SEARCH % ('', '(state << 1) & 128u'), '   return float4(pt_search(pt_st, segs, key, in.uv), 0, 1);'),
    'pt_typed': ('''__attribute__((noinline)) static float2 pt_search(device const Seg *s, int key)
{
   int n = s[0].count;
   device const Seg *p = s + 1;
   while (n > 1) {
      const int half_n = n >> 1;
      device const Seg *q = p + half_n;
      const bool left = q->count > key;
      p = left ? p : q;
      n = left ? half_n : n - half_n;
   }
   return float2(p->p1) * p->recip_n;
}''', '   return float4(pt_search(segs, key), 0, 1);'),
    'pt_layout_arr': ('''__attribute__((noinline)) static float pt_arr(device const ArrSeg *s, int key)
{
   device const float *f = (device const float *)s;
   int n = int(s[0].data[0]);
   device const ArrSeg *p = s + 1;
   while (n > 1) {
      const int half_n = n >> 1;
      device const ArrSeg *q = p + half_n;
      const bool left = int(q->data[1]) > key;
      p = left ? p : q;
      n = left ? half_n : n - half_n;
   }
   return p->x + f[key];
}''', '   return float4(pt_arr(arr, key), 0, 0, 1);'),
}
os.makedirs('src', exist_ok=True)
with open('list.txt', 'w') as lst:
    for name, (extra, body) in bodies.items():
        open('src/%s.metal' % name, 'w').write(H % (extra, name, body))
        for st in ('00000000', '40000000'):
            lst.write('@LL@/%s.ll\t%s\t0=%s\n' % (name, name, st))
print(len(bodies))
