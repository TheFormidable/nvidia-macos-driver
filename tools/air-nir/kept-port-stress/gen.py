# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept-port-stress/gen.py (round 16; round 17 added part 5's switches and splits, part 6's helpers with branches, part 8's shared arms): CFG stress variants for the kept-buffer port, each a fragment reading buffers at indices of loop counters,
# [[position]] or loaded values, in loops, ifs, nests, breaks, continues and switches; compiled by run.sh and compared
# with the translator by airsweep (KSELF: the road's decision against the translator's lowered module)
import itertools, os
H = '''#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
fragment float4 %s(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], device const float *d [[buffer(1)]],
                   device const uint *ix [[buffer(2)]])
{
   float4 acc = 0;
   const int n = int(in.uv.x * 4.0f) + 2;
%s
   return acc;
}
'''
U = '#pragma clang loop unroll(disable)\n'
bodies = {
 'self': U + '   for (int i = 0; i < 4; i++) acc += w[i];',
 'self_n': U + '   for (int i = 0; i < n; i++) acc += w[i];',
 'dowhile_inner': U + '   for (int i = 0; i < 4; i++) {\n' + U + '      for (int j = 0; j < 4; j++) acc += w[i * 4 + j];\n      acc *= 0.5f;\n   }',
 'if_in_loop': U + '   for (int i = 0; i < 4; i++) {\n      float4 v = w[i];\n      if (in.uv.x > 0.5f) v *= 2.0f;\n      acc += v;\n   }',
 'ifelse_in_loop': U + '   for (int i = 0; i < 4; i++) {\n      float4 v = w[i];\n      if (in.uv.x > 0.5f) v *= 2.0f; else v += 1.0f;\n      acc += v;\n   }',
 'nested_ifs': '   if (in.uv.x > 0) { acc += w[1]; if (in.uv.y > 0) { acc += w[2]; if (in.uv.x > in.uv.y) acc += w[3]; } }',
 'ifelse_chain': '   if (in.uv.x > 0.5f) acc += w[1]; else if (in.uv.y > 0.5f) acc += w[2]; else acc += w[3];',
 'loop_in_if': '   if (in.uv.x > 0) {\n' + U + '      for (int i = 0; i < 4; i++) acc += w[i];\n   }',
 'break': U + '   for (int i = 0; i < 8; i++) { if (w[i].x > 0.5f) break; acc += w[i]; }',
 'continue': U + '   for (int i = 0; i < 8; i++) { if (in.uv.x > float(i) * 0.1f) continue; acc += w[i]; }',
 'while': '   int i = 0;\n' + U + '   while (i < n) { acc += w[i]; i += 1; }',
 'two_loops': U + '   for (int i = 0; i < 4; i++) acc += w[i];\n' + U + '   for (int j = 0; j < 4; j++) acc += w[j + 4];',
 'three_level': U + '   for (int i = 0; i < 2; i++) {\n' + U + '      for (int j = 0; j < 2; j++) {\n' + U + '         for (int k = 0; k < 2; k++) acc += w[i * 4 + j * 2 + k];\n      }\n   }',
 'switch': '   switch (int(in.uv.x * 3.0f)) { case 0: acc += w[0]; break; case 1: acc += w[1]; break; default: acc += w[2]; }',
 'data_index': '   acc += w[ix[uint(in.pos.x)] & 7];',
 'data_and_counter': U + '   for (int i = 0; i < 4; i++) acc += w[i] * d[ix[i] & 15];',
 'device_counter': U + '   for (int i = 0; i < 4; i++) acc.x += d[i * 2];',
 'pos_index': '   if (in.pos.x < 32.0f) acc.x += d[int(in.pos.x) + int(in.pos.y) * 64];',
 'pos_index_loop': U + '   for (int i = 0; i < 3; i++) acc.x += d[int(in.pos.x) * 3 + i];',
 'merge_latch': U + '   for (int i = 0; i < 4; i++) {\n' + U + '      for (int j = 0; j < 4; j++) {\n         float4 v = w[i * 4 + j];\n         if (in.uv.x > 0.5f) v *= 2.0f; else if (in.uv.y > 0.5f) v *= 3.0f;\n         acc += v;\n      }\n   }',
 'loop_after_ifs': '   if (in.uv.x > 0) { acc += 1; if (in.uv.y > 0) acc += 2; }\n' + U + '   for (int i = 0; i < 4; i++) acc += w[i];',
 'select_index': '   acc += w[in.uv.x > 0 ? 1 : 2];',
 'phi_index': '   int k = 0;\n   if (in.uv.x > 0) k = 3; else k = 5;\n   acc += w[k];',
 'loop_phi_select': U + '   for (int i = 0; i < 4; i++) acc += w[in.uv.y > 0 ? i : i + 4];',
}
os.makedirs('src', exist_ok=True)
for name, body in bodies.items():
    open('src/s_%s.metal' % name, 'w').write(H % ('s_' + name, body))
print(len(bodies))
U2 = U
more = {
 'while2': '   int i = 0;\n' + U2 + '   while (i < n) { acc += w[i]; i = i + 1; }',
 'sibling_shared': '   if (in.uv.x > 0) { if (in.uv.y > 0) acc += w[1]; else acc += w[5]; } else { if (in.uv.y > 0.5f) acc += w[2]; }',
 'deep_chain': '   if (in.uv.x > 0) { acc += w[1]; if (in.uv.y > 0) { acc += w[2]; if (in.uv.x > 0.5f) { acc += w[3]; if (in.uv.y > 0.5f) acc += w[4]; } } }',
 'loop_hdr_sel': U2 + '   for (int i = 0; i < 4; i++) {\n' + U2 + '      for (int j = 0; j < 4; j++) { if (in.uv.x > 0.25f) acc += w[i * 4 + j]; else acc -= w[j]; }\n   }',
 'inner_two': U2 + '   for (int i = 0; i < 3; i++) {\n' + U2 + '      for (int j = 0; j < 2; j++) acc += w[i * 2 + j];\n' + U2 + '      for (int k = 0; k < 2; k++) acc += w[i + k * 4];\n   }',
 'break_if': U2 + '   for (int i = 0; i < 8; i++) { acc += w[i]; if (in.uv.x > float(i) * 0.2f) { if (in.uv.y > 0) break; } }',
 'ret_early': '   if (in.uv.x > 0.9f) return w[1];\n' + U2 + '   for (int i = 0; i < 4; i++) acc += w[i];',
 'loop_sel_phi_latch': U2 + '   for (int i = 0; i < 4; i++) {\n' + U2 + '      for (int j = 0; j < 3; j++) acc += w[j];\n      float s = in.uv.x > 0 ? 1.0f : 2.0f;\n      acc *= s;\n   }',
 'counter_mix': U2 + '   for (int i = 0; i < 4; i++) acc += w[(i * 3 + int(in.pos.x)) & 15];',
 'pos_shift': '   acc.x += d[(uint(in.pos.x) >> 1) + (uint(in.pos.y) << 5)];',
 'ifs_then_loop_then_ifs': '   if (in.uv.x > 0) acc += 1;\n' + U2 + '   for (int i = 0; i < 4; i++) acc += w[i];\n   if (in.uv.y > 0) acc += w[7]; else acc -= w[6];',
 'loop_counter_data_mix': U2 + '   for (int i = 0; i < 4; i++) acc += w[i + int(d[0])];',
 'nested_if_in_loop_shared': U2 + '   for (int i = 0; i < 4; i++) {\n      float4 v = w[i];\n      if (in.uv.x > 0) { v += 1; if (in.uv.y > 0) v *= 2; }\n      acc += v;\n   }',
 'two_selfloops_seq': U2 + '   for (int i = 0; i < 4; i++) acc += w[i];\n   acc *= 0.5f;\n' + U2 + '   for (int j = 0; j < 4; j++) acc += w[j + 4] * acc.x;',
}
for name, body in more.items():
    open('src/s_%s.metal' % name, 'w').write(H % ('s_' + name, body))
print(len(more))

U3 = U
part5 = {
 'sw_ladder': '   int q = int(in.uv.x * 2.0f + 2.0f);\n   switch (q) { case 1: acc += w[1]; break; case 2: acc = w[3];\n' + U3 + '      for (int i = 0; i < 3; i++) acc += w[i]; break; case 3: acc = w[4];\n' + U3 + '      for (int i = 0; i < 2; i++) acc += w[i + 4];\n' + U3 + '      for (int j = 0; j < 2; j++) acc *= w[j].x; break; }',
 'sw_kept': '   int q = int(in.uv.x * 2.0f + 2.0f); int k;\n   switch (q) { case 1: k = 4; break; case 2: k = 6; break; default: k = 0; break; }\n' + U3 + '   for (int i = 0; i < 2; i++) acc += w[i + k];',
 'sw_both': '   int q = int(in.uv.x * 2.0f + 2.0f); int k;\n   switch (q) { case 1: k = 4; break; case 2: k = 6; break; default: k = 0; break; }\n   switch (q) { case 1: acc = w[k]; break; case 2: acc = w[1];\n' + U3 + '      for (int i = 0; i < 2; i++) acc += w[i + k]; break; }',
 'loop_in_if_phi': '   float2 t = 0;\n   if (in.uv.y > 0) { t = float2(w[7].x, 0);\n' + U3 + '      for (int i = 0; i < 4; i++) t += w[i].xy; }\n   acc = float4(t, 0, 1);',
 'loop_in_if_data': '   float2 t = 0;\n   if (in.uv.y > 0) { t = float2(w[7].x, 0);\n' + U3 + '      for (int i = 0; i < 4; i++) t.x += d[ix[i] & 7]; }\n   acc = float4(t, 0, 1);',
 'selfloop_into_selfloop': '   acc = w[7];\n' + U3 + '   for (int i = 0; i < 3; i++) acc += w[i];\n' + U3 + '   for (int j = 0; j < 3; j++) acc = acc * 0.5f + w[j + 3];',
 'sw_in_loop': U3 + '   for (int i = 0; i < 4; i++) { switch (i & 1) { case 0: acc += w[i]; break; default: acc -= w[i]; break; } }',
}
for name, body in part5.items():
    open('src/s_%s.metal' % name, 'w').write(H % ('s_' + name, body))
print(len(part5))
HH = """#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
__attribute__((noinline)) static float4 shade(float4 c, float2 uv)
{
%s
}
fragment float4 %s(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], device const float *d [[buffer(1)]],
                   device const uint *ix [[buffer(2)]])
{
   float4 acc = 0;
%s
}
"""
part6 = {
 'helper_if': ('   if (uv.x > 0) c *= 2.0f; else c += 1.0f;\n   return c;', U + '   for (int i = 0; i < 4; i++) acc += w[i];\n   return shade(acc, in.uv);'),
 'helper_loop': ('   float4 r = c;\n' + U + '   for (int i = 0; i < 3; i++) r = r * 0.5f + float4(uv, 0, 1);\n   return r;', '   acc = w[int(in.uv.x * 2.0f + 2.0f) & 3];\n   return shade(acc, in.uv);'),
 'helper_mid': ('   if (uv.y > 0.5f) return c * 3.0f;\n   return c;', '   acc = shade(w[1], in.uv);\n' + U + '   for (int i = 0; i < 2; i++) acc += w[i + 2];\n   return acc;'),
}
for name, (hbody, body) in part6.items():
    open('src/s_%s.metal' % name, 'w').write(HH % (hbody, 's_' + name, body))
print(len(part6))
part8 = {
 'shared_arm': '   if (in.uv.x > 0.0f && d[uint(in.pos.y) & 7u] > 0.5f) {\n      acc = w[7];\n' + U + '      for (int i = 0; i < 3; i++) acc = acc * 0.5f + w[i];\n   } else acc = w[6] * 0.25f;',
 'shared_arm3': '   if (in.uv.x > 0.0f && d[uint(in.pos.y) & 7u] > 0.5f && d[uint(in.pos.x) & 7u] > 0.25f) acc = w[1] + w[2];\n   else acc = w[3];\n' + U + '   for (int i = 0; i < 2; i++) acc += w[i + 4];',
}
for name, body in part8.items():
    open('src/s_%s.metal' % name, 'w').write(H % ('s_' + name, body))
print(len(part8))
