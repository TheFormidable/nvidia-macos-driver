# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept-port-stress/gen_gate.py (round 23, piece 5a; GEN= for run_fc.sh): a fragment function's arguments under a
# function-constant gate that the translator keeps, as CoreAnimation's fixed_frag_lpf_cpf has them (dest_2 under
# has_dest_2, point_coord under has_point_coord): the gate a global the static initializer computes from the function
# constants through branches (a phi), to which static_init_int_global_values gives no value, so
# specialize_function_constant_metadata leaves the node as it is. meta's fragment parse then binds the argument as its
# kind (primary_role skips "function_constant"), a system value excepted (present_system_value_role: no binding, a
# ZeroValue, which stage_input's const_zero makes an OpUndef). Each fragment reads two device buffers, d at an index
# from a varying (no data: not kept) and e at an index loaded from the constant buffer (data: kept), with one gated
# argument of each kind (a [[color(n)]] input, a [[point_coord]], a texture sampled, a fragment input, a device buffer
# read at a constant index); the gate on and off by the constants. gt_tloc's array of textures asks (not ported).
import os
H = '''#include <metal_stdlib>
using namespace metal;
constant bool fc_a [[function_constant(0)]];
constant uchar fc_n0 [[function_constant(1)]];
constant uchar fc_n1 [[function_constant(2)]];
constant uchar fc_n2 [[function_constant(3)]];
constant bool gate = fc_a || (fc_n0 < 3 && uint(fc_n0) + uint(fc_n1) > 2u) || fc_n2 == 3;
struct VOut { float4 pos [[position]]; float2 uv; };
struct VOut2 { float4 pos [[position]]; float2 uv; float4 extra [[function_constant(gate)]]; };
fragment float4 %s(%s in [[stage_in]], constant uint4 *w [[buffer(0)]], device const float *d [[buffer(3)]],
                   device const float *e [[buffer(4)]]%s)
{
   float4 acc = float4(d[uint(in.uv.x * 8.0) & 7u], e[w[0].x & 15u], 0.0, 1.0);
   if (gate) {
%s
   }
   return acc;
}
'''
kinds = {
    'gt_rt': ('VOut', ', float4 dst [[color(2), function_constant(gate)]]', '      acc += dst * 0.5;'),
    'gt_pc': ('VOut', ', float2 pc [[point_coord, function_constant(gate)]]', '      acc.xy += pc;'),
    'gt_tex': ('VOut', ', texture2d<float> tx [[texture(1), function_constant(gate)]], sampler sm [[sampler(0)]]',
               '      acc += tx.sample(sm, in.uv);'),
    'gt_buf': ('VOut', ', device const float4 *g [[buffer(5), function_constant(gate)]]', '      acc += g[1];'),
    'gt_vin': ('VOut2', '', '      acc += in.extra;'),
    'gt_tloc': ('VOut', ', array<texture2d<float>, 2> ta [[texture(2), function_constant(gate)]], sampler sm [[sampler(0)]]',
                '      acc += ta[1].sample(sm, in.uv);'),
}
os.makedirs('src', exist_ok=True)
with open('list.txt', 'w') as lst:
    for name, (vin, args, body) in kinds.items():
        open('src/%s.metal' % name, 'w').write(H % (name, vin, args, body))
        for a, n0, n1, n2 in ((1, 0, 0, 0), (0, 1, 2, 0), (0, 0, 0, 0)):
            lst.write('@LL@/%s.ll\t%s\t0=%02x,1=%02x,2=%02x,3=%02x\n' % (name, name, a, n0, n1, n2))
print(len(kinds))
