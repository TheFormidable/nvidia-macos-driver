// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31, the linked functions' measure: a colour conversion of the signature MPSImage's reduce_statistics_intermediate
// calls (color_conversion: a colour and a constant block) that does not read its block
#include <metal_stdlib>
using namespace metal;
[[visible]] float4 color_conversion(float4 c, constant uchar *p) { return c.bgra; }
