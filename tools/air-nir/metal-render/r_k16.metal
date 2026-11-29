// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 16, part 1 of the kept-buffer port (nvk_air_to_nir.c air_k16_part1): two buffers the translator's module keeps no
// descriptor for, decided by the road without that module. The vertex stage reads its points through a helper Apple's
// compiler leaves a function (noinline: RenderBox's path and stroke helpers are such), at an index built of the helper's
// parameters, [[vertex_id]] and [[instance_id]]: the frontend's pre-pass asks about it (a helper's parameter), and the
// translator's index is an OpLoad of VertexIndex and InstanceIndex through conversions and shifts, which reaches no data.
// The fragment stage reads one byte of a device buffer at an index built of [[position]] through floor, min and a float
// to integer conversion (CoreAnimation's buffer_image_blit_frag_lpf is such): asked (the conversion is a call), and the
// translator's index is FragCoord's load, OpExtInst, an OpConvertFToS with its NaN select, again no data.
#include <metal_stdlib>
using namespace metal;
struct K16P { float2 pos; float2 uv; float k; };
__attribute__((noinline)) static K16P rk16_point(device const K16P *pts, ushort i, ushort j)
{
   return pts[((i >> 1) << 1) + (i & 1) + j * 6];
}
struct VOut { float4 pos [[position]]; float2 uv [[flat]]; float k [[flat]]; };
vertex VOut rk16_vs(ushort vid [[vertex_id]], ushort iid [[instance_id]], device const K16P *pts [[buffer(1)]])
{
   const K16P p = rk16_point(pts, vid, iid);
   VOut o;
   o.pos = float4(p.pos, 0, 1);
   o.uv = p.uv;
   o.k = p.k;
   return o;
}
fragment float4 rk16_fs(VOut in [[stage_in]], device const uchar *bytes [[buffer(2)]])
{
   const float x = min(floor(in.pos.x), 63.0f), y = min(floor(in.pos.y), 63.0f);
   return float4(float(bytes[int(x + y * 64.0f)]) / 255.0f, in.uv, in.k);
}
