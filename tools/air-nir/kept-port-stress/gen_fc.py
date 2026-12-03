# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept-port-stress/gen_fc.py (round 18): function-constant variants for part 1 of the kept-buffer port, each a fragment
# whose branches, indices, switches, selects and gated arguments depend on function constants, written to src/ with
# list.txt naming each function with several constant sets ("path<TAB>entry<TAB>index=hex,..."); run_fc.sh compiles
# and compares them with the translator (KSELF) and with its planner's blocks (tools/air-nir/kept_port_blocks.py)
import os
H = '''#include <metal_stdlib>
using namespace metal;
constant bool fa [[function_constant(0)]];
constant bool fb [[function_constant(1)]];
constant int fi [[function_constant(2)]];
constant uchar fu [[function_constant(3)]];
constant float ff [[function_constant(4)]];
constant int fopt [[function_constant(5)]];
constant bool fand = fa && fb;
constant bool fnot = !fa;
struct VOut { float4 pos [[position]]; float2 uv; };
fragment float4 %s(VOut in [[stage_in]], constant float4 *w [[buffer(0)]], device const float *d [[buffer(1)]]%s)
{
   float4 acc = 0;
%s
   return acc;
}
'''
U = '#pragma clang loop unroll(disable)\n'
G = ', constant float4 *g [[buffer(2), function_constant(fa)]]'
IX = ', device const uint *ix [[buffer(3)]]'
bodies = {
 'if_loop': ('', '   if (fa) {\n' + U + '      for (int i = 0; i < 4; i++) acc += w[i];\n   }\n   if (in.uv.x > 0) acc += w[5];'),
 'index': ('', '   acc += w[fi];\n   if (in.uv.x > 0) acc += w[1];'),
 'index_loop': ('', U + '   for (int i = 0; i < 3; i++) acc += w[fi + i];'),
 'switch': ('', '   switch (fi) { case 0: acc += w[0]; break; case 1: acc += w[1]; break; case 3: acc += w[3]; break; default: acc += w[7]; }\n   if (in.uv.y > 0) acc += w[2];'),
 'nested': ('', '   if (fa) { if (fb) acc += w[1]; else acc += w[2]; } else acc += w[3];\n   if (in.uv.x > 0.5f) acc *= 2.0f;'),
 'not': ('', '   if (!fa) {\n' + U + '      for (int i = 0; i < 2; i++) acc += w[i];\n   }\n   acc += w[6];'),
 'derived': ('', '   if (fand) acc += w[1];\n   if (fnot) acc += w[2];\n   if (in.uv.x > 0) acc += w[3];'),
 'cmp_gt': ('', '   if (fi > 2) acc += w[1]; else acc += w[2];\n   if (in.uv.x > 0) acc += w[4];'),
 'uchar_eq': ('', '   if (fu == 255) acc += w[1];\n   if (fu == 1) acc += w[2];\n   if (in.uv.x > 0) acc += w[3];'),
 'float_fc': ('', '   if (ff > 0.5f) acc += w[1];\n   if (in.uv.x > 0) acc += w[2];'),
 'select': ('', '   float s = fa ? 2.0f : 0.5f;\n   acc += w[1] * s;\n   if (in.uv.x > 0) acc += w[2];'),
 'select_index': ('', '   acc += w[fa ? 1 : 5];\n   if (in.uv.x > 0) acc += w[2];'),
 'gated': (G, '   if (fa) acc += g[1];\n   if (in.uv.x > 0) acc += w[2];'),
 'gated_loop': (G, '   if (fa) {\n' + U + '      for (int i = 0; i < 3; i++) acc += g[i];\n   }\n   acc += w[0];'),
 'data_in_arm': ('', '   if (fa) acc.x += d[uint(w[0].x) & 7]; else acc.x += d[int(in.pos.x)];'),
 'loop_fc_bound': ('', U + '   for (int i = 0; i < fi; i++) acc += w[i];'),
 'two_fc': ('', '   if (fa) acc += w[1];\n   if (fb) {\n' + U + '      for (int i = 0; i < 2; i++) acc += w[i + 2];\n   }\n   if (in.uv.x > 0) acc += w[6];'),
 'fc_and_value': ('', '   if (fa && in.uv.x > 0) acc += w[1]; else acc += w[2];'),
 # round 18: constants the TIR fold leaves (an and of a folded load), folded by the SPIR-V's constfold after planning
 'cfold_kept': (IX, '   if ((fi & 2) != 0) acc.x += d[ix[0] & 7];\n   if (in.uv.x > 0) acc += w[3];'),
 'cfold_kept_loop': (IX, '   if ((fi & 1) == 0) {\n' + U + '      for (int i = 0; i < 2; i++) acc.x += d[ix[i] & 7];\n   }\n   acc += w[2];'),
 'cfold_kept_select': (IX, '   acc.x += d[(fi & 2) != 0 ? ix[1] & 7 : 3];\n   if (in.uv.x > 0) acc += w[3];'),
 # round 18: air.is_function_constant_defined, of a constant given and not
 'defined_if': ('', '   if (is_function_constant_defined(fopt)) acc += w[1]; else acc += w[2];\n   if (in.uv.x > 0) acc += w[3];'),
 'defined_loop': ('', '   if (!is_function_constant_defined(fopt)) {\n' + U + '      for (int i = 0; i < 2; i++) acc += w[i + 4];\n   }\n   acc += w[0];'),
 'defined_select': ('', '   acc += w[is_function_constant_defined(fopt) ? 1 : 6];\n   if (in.uv.y > 0) acc += w[2];'),
 'defined_and_fc': ('', '   if (is_function_constant_defined(fopt) && fa) acc += w[1];\n   if (fb) acc += w[2];\n   if (in.uv.x > 0) acc += w[3];'),
}
os.makedirs('src', exist_ok=True)
sets = []
for a in (0, 1):
    for b in (0, 1):
        for i in (0, 3):
            sets.append('0=%02x,1=%02x,2=%02x000000,3=%02x,4=0000003f' % (a, b, i, 255 if (a ^ b) else 1))
with open('list.txt', 'w') as lst:
    for name, (extra, body) in bodies.items():
        open('src/f_%s.metal' % name, 'w').write(H % ('f_' + name, extra, body))
        for s in sets + ([x + ',5=03000000' for x in sets[:4]] if name.startswith('defined') else []):
            lst.write('@LL@/f_%s.ll\tf_%s\t%s\n' % (name, name, s))
        lst.write('@LL@/f_%s.ll\n' % name)   # and without constants
print(len(bodies))
