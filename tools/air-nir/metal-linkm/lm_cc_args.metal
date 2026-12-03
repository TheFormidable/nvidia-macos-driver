// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 31, the linked functions' measure: the same colour conversion reading a matrix from its constant block
#include <metal_stdlib>
using namespace metal;
[[visible]] float4 color_conversion(float4 c, constant uchar *p) { return (*(constant float4x4 *)p) * c; }
