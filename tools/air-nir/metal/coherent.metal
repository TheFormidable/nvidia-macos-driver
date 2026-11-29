// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 19: coherent(device) buffers (air.store.device_coherent / air.load.device_coherent, as MPS's single-pass scan
// writes them): stored, read back by the same thread, and summed. The translator emits them as plain stores and loads.
#include <metal_stdlib>
using namespace metal;
kernel void coherent_k(device const uint *in [[buffer(0)]], coherent(device) device uint *mid [[buffer(1)]],
                       device float *out [[buffer(2)]], coherent(device) device float *fmid [[buffer(3)]],
                       uint gid [[thread_position_in_grid]])
{
   mid[gid] = in[gid] * 3u + 1u;
   fmid[gid] = float(in[gid]) * 0.5f;
   out[gid] = float(mid[gid]) + fmid[gid];
}
