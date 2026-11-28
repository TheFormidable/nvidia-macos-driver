// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// vis_k's visible function (round 13)
#include <metal_stdlib>
using namespace metal;

[[visible]] float visk_fx(float x, uint i) { return x * 3.0f + float(i & 7u) - 0.5f; }
