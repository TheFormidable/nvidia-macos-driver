// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31: the functions of k31_vft's table: neither reads the byte buffer it is handed; k31_vb keeps the texture in a
// local object indexed at run time
#include <metal_stdlib>
using namespace metal;
[[visible]] float k31_va(float x, uint i, device const uchar *aux, texture2d<float> tx) { return x * 3.0f; }
struct K31Hold { texture2d<float> t; uint at; };
[[visible]] float k31_vb(float x, uint i, device const uchar *aux, texture2d<float> tx)
{
   thread K31Hold h[2] = { { tx, i & 3u }, { tx, (i + 1u) & 3u } };
   const uint k = (i >> 2) & 1u;
   return x + h[k].t.read(uint2(h[k].at, 0)).x;
}
