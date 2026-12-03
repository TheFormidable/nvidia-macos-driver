#version 450
// tools/vk-interlock: a read-modify-write of one texel per fragment. Built twice: with -DINTERLOCK the read and the write
// sit between beginInvocationInterlockARB and endInvocationInterlockARB (pixel_interlock_ordered), without it bare.
// mode bit 0: the write is v * 31 + prim + 1 (right only in primitive order) instead of v + 1 (right in any order).
// mode bit 1: gl_SampleMaskIn[0] of every fragment is stored at ticket[(y * w + x) * n + prim].
#ifdef INTERLOCK
#extension GL_ARB_fragment_shader_interlock : require
layout(pixel_interlock_ordered) in;
#endif
layout(push_constant) uniform PC { uint mode; uint n; uint w; uint h; } pc;
layout(set = 0, binding = 0, r32ui) uniform uimage2D counter;
layout(set = 0, binding = 1, std430) buffer T { uint ticket[]; } t;
layout(location = 0) flat in uint prim;
layout(location = 0) out vec4 color;
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
#ifdef INTERLOCK
    beginInvocationInterlockARB();
#endif
    uint v = imageLoad(counter, p).r;
    v = (pc.mode & 1u) != 0u ? v * 31u + prim + 1u : v + 1u;
    imageStore(counter, p, uvec4(v));
#ifdef INTERLOCK
    endInvocationInterlockARB();
#endif
    if ((pc.mode & 2u) != 0u) t.ticket[(uint(p.y) * pc.w + uint(p.x)) * pc.n + prim] = uint(gl_SampleMaskIn[0]);
    color = vec4(1.0);
}
