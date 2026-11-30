// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 20: the functions of vft_k's visible function table
#include <metal_stdlib>
using namespace metal;

[[visible]] float vft_a(float x, uint i) { return x * 2.0f + 1.0f; }
[[visible]] float vft_b(float x, uint i) { return x - float(i); }
[[visible]] float vft_c(float x, uint i) { return x * 0.5f + float(i & 3u); }
