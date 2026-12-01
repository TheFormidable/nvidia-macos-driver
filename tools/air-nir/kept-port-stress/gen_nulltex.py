# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept-port-stress/gen_nulltex.py (round 23, piece 3; GEN= for run_fc.sh): a texture a function constant disables,
# passed to a helper that samples or reads it in a block a state from another function constant decides (RenderBox's
# primitive_image: its noise texture under image_dither, passed to Image::sample, sampled under a bit of the shader
# state), beside a structure of two fixed arrays read at an index from data (piece 1's Tables, the buffer asked). The
# translator binds such a texture to a zero pointer and folds every sample or read of it to a null result
# (air_calls/images: lower_null_texture_result), so it is no data; the road's own translation drops the block once the
# state is folded into the inlined helper. Each fragment with the texture disabled (0=00) and bound (0=01), the state
# 0. The port decides where the texture is only sampled or read (air_k23_null_texture) and never counts the null result
# as data: nt_index's index from it, nt_mixed's helper sampling a disabled and a bound texture at one parameter and
# nt_width's size query ask the translator.
import os
H = '''#include <metal_stdlib>
using namespace metal;
constant bool nt_on [[function_constant(0)]];
constant uint nt_state [[function_constant(1)]];
struct Tables { half a[64]; half b[64]; };
struct VOut { float4 pos [[position]]; float2 uv; };
__attribute__((noinline)) static half nt_out(uint m, device const Tables *t, uint ix)
{
   device const half *arr = (m & 1u) ? t->b : t->a;
   return arr[ix];
}
%s
fragment float4 %s(VOut in [[stage_in]], texture2d<half> img [[texture(0)]], sampler smp [[sampler(0)]],
                   texture2d<half> noise [[texture(3), function_constant(nt_on)]], texture2d<half> other [[texture(4)]],
                   constant uint4 *w [[buffer(0)]], device const float *d [[buffer(3)]], device const Tables *t [[buffer(4)]])
{
   const uint ix = w[0].x & 63u;
   float4 acc = float4(img.sample(smp, in.uv)) * float(nt_out(w[0].y, t, ix));
%s
   return acc;
}
'''
NS = '   constexpr sampler ns(filter::nearest);\n'
bodies = {
    'nt_helper': ('''__attribute__((noinline)) static half4 nt_noise(uint m, texture2d<half> n, float2 uv)
{
   half4 c = half4(0);
   if (m & 0x80000000u) {
      constexpr sampler ns(filter::nearest);
      c = n.sample(ns, uv * 0.03125);
   }
   return c;
}''', '   acc += float4(nt_noise(nt_state, noise, in.uv));'),
    'nt_read': ('''__attribute__((noinline)) static half4 nt_rd(uint m, texture2d<half> n, uint2 p)
{
   return (m & 0x80000000u) ? n.read(p) : half4(0);
}''', '   acc += float4(nt_rd(nt_state, noise, uint2(in.pos.xy)));'),
    'nt_chain': ('''__attribute__((noinline)) static half4 nt_inner(texture2d<half> n, float2 uv)
{
   constexpr sampler ns(filter::nearest);
   return n.sample(ns, uv);
}
__attribute__((noinline)) static half4 nt_outer(uint m, texture2d<half> n, float2 uv)
{
   return (m & 0x80000000u) ? nt_inner(n, uv * 0.5) : half4(0);
}''', '   acc += float4(nt_outer(nt_state, noise, in.uv));'),
    'nt_index': ('''__attribute__((noinline)) static float nt_ix(uint m, texture2d<half> n, float2 uv, device const float *d)
{
   constexpr sampler ns(filter::nearest);
   return (m & 0x80000000u) ? d[uint(n.sample(ns, uv).x * 4.0h)] : 0.0;
}''', '   acc.x += nt_ix(nt_state, noise, in.uv, d);'),
    'nt_mixed': ('''__attribute__((noinline)) static half4 nt_any(uint m, texture2d<half> n, float2 uv)
{
   constexpr sampler ns(filter::nearest);
   return (m & 0x80000000u) ? n.sample(ns, uv) : half4(0);
}''', '   acc += float4(nt_any(nt_state, noise, in.uv)) + float4(nt_any(w[0].z, other, in.uv * 0.5));'),
    'nt_width': ('''__attribute__((noinline)) static float nt_w(uint m, texture2d<half> n)
{
   return (m & 0x80000000u) ? float(n.get_width()) : 0.0;
}''', '   acc.y += nt_w(nt_state, noise);'),
}
os.makedirs('src', exist_ok=True)
with open('list.txt', 'w') as lst:
    for name, (extra, body) in bodies.items():
        open('src/%s.metal' % name, 'w').write(H % (extra, name, body))
        for on in (0, 1):
            lst.write('@LL@/%s.ll\t%s\t0=%02x,1=00000000\n' % (name, name, on))
print(len(bodies))
