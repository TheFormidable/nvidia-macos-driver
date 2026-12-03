# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept-port-stress/gen_call.py (round 18): part 2 of the kept-buffer port, buffers passed to helpers with branches (not
# inlined by Apple's compiler): the entry's argument itself, a helper's parameter passed on, a GEP of the buffer (a
# cursor the port does not take), indices of counters, positions, the helper's parameters and loaded values; written to
# src/ with list.txt, compiled and compared with the translator by run_fc.sh (KSELF: the road's decision against the
# translator's lowered module)
import os
H = '''#include <metal_stdlib>
using namespace metal;
struct VOut { float4 pos [[position]]; float2 uv; };
%s
fragment float4 %s(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], device const float4 *d [[buffer(1)]],
                   device const uint *ix [[buffer(2)]])
{
   float4 acc = w[0];
   if (in.uv.y > 0.0f)
      acc += w[1];
%s
   return acc;
}
'''
U = '#pragma clang loop unroll(disable)\n'
N = '__attribute__((noinline)) static '
helpers = {
 'counter': (N + 'float4 h(device const float4 *s, float2 uv)\n{\n   float4 r = 0;\n' + U + '   for (int i = 0; i < 3; i++) r += s[i];\n   if (uv.x > 0.25f) r = r * 0.5f + s[4];\n   return r;\n}',
             '   acc += h(d, in.uv);'),
 'param_index': (N + 'float4 h(device const float4 *s, int k, float2 uv)\n{\n   float4 r = s[k];\n   if (uv.x > 0.25f) r += s[k + 1];\n   return r;\n}',
                 '   acc += h(d, int(in.pos.x) & 7, in.uv);'),
 'two_buffers': (N + 'float4 h(device const float4 *s, constant float4 *c, float2 uv)\n{\n   float4 r = c[2];\n   if (uv.x > 0.25f) r += s[3];\n   return r;\n}',
                 '   acc += h(d, w, in.uv);'),
 'passed_on': (N + 'float4 g(device const float4 *s, float2 uv)\n{\n   float4 r = s[1];\n   if (uv.y > 0.5f) r *= 2.0f;\n   return r;\n}\n' +
               N + 'float4 h(device const float4 *s, float2 uv)\n{\n   float4 r = s[0];\n   if (uv.x > 0.25f) r += g(s, uv);\n   return r;\n}',
               '   acc += h(d, in.uv);'),
 'data_index': (N + 'float4 h(device const float4 *s, device const uint *x, float2 uv)\n{\n   float4 r = 0;\n   if (uv.x > 0.25f) r = s[x[3] & 7];\n   return r;\n}',
                '   acc += h(d, ix, in.uv);'),
 'cursor_gep': (N + 'float4 h(device const float4 *s, float2 uv)\n{\n   float4 r = s[0];\n   if (uv.x > 0.25f) r += s[1];\n   return r;\n}',
                '   acc += h(d + (int(in.pos.x) & 3), in.uv);'),
 'loop_in_helper_pos': (N + 'float4 h(device const float4 *s, int b, float2 uv)\n{\n   float4 r = 0;\n' + U + '   for (int i = 0; i < 2; i++) r += s[b + i];\n   if (uv.x > 0.5f) r *= 0.5f;\n   return r;\n}',
                        '   acc += h(d, int(in.pos.y) & 3, in.uv);'),
 'called_twice': (N + 'float4 h(device const float4 *s, int k, float2 uv)\n{\n   float4 r = s[k];\n   if (uv.x > 0.25f) r *= 2.0f;\n   return r;\n}',
                  '   acc += h(d, 1, in.uv);\n   if (in.uv.x > 0.5f)\n      acc += h(d, 2, in.uv);'),
}
os.makedirs('src', exist_ok=True)
with open('list.txt', 'w') as lst:
    for name, (helper, body) in helpers.items():
        open('src/c_%s.metal' % name, 'w').write(H % (helper, 'c_' + name, body))
        lst.write('@LL@/c_%s.ll\n' % name)
print(len(helpers))
