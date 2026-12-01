#version 450
// tools/vk-interlock (plan-2): what the ordering ticket is, fragment by fragment, and waits built on it. Needs the probe
// build of NAK with NAK_PROBE_INTERLOCK=3: beginInvocationInterlockARB reads the ticket (S2R 0x0f) and gl_SampleMaskIn[0]
// gives it. mode bits (push constant):
//   1   the write is v * 31 + prim + 1 (right only in primitive order), else v + 1
//   4   with 2: record only pixel (0,0)'s fragments
//   2   record every fragment: rec[i] = (pixel | lane << 16, prim, ticket, warp serial | gl_PrimitiveID << 12), i taken
//       by an atomic right
//       after the ticket is read (so i is the order the tickets arrive in)
//   32  wait W1 (plan-1's): per pixel, serving[pixel] == ticket >> 16, set by the fragment of primitive 0 (so only for
//       draws whose primitive 0 covers every pixel, and every primitive every pixel: the ticket counts per quad, by
//       conflicts, so a pixel a primitive leaves out sees a gap); serving[pixel] += 1 at the end
// Every spin is bounded (SPIN_LIMIT); a fragment that gives up counts itself in r.giveups and goes on.
#extension GL_ARB_fragment_shader_interlock : require
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_ballot : require
layout(pixel_interlock_ordered) in;
#define SPIN_LIMIT ((pc.mode >> 16u) != 0u ? (1u << (pc.mode >> 16u)) : 200000u)   // mode bits 16+: log2 of the bound
layout(push_constant) uniform PC { uint mode; uint n; uint w; uint h; } pc;
layout(set = 0, binding = 0, r32ui) uniform uimage2D counter;
layout(set = 0, binding = 3, std430) buffer RB { uint nrec; uint warps; uint giveups; uint cap; uvec4 rec[]; } r;
layout(set = 0, binding = 4, std430) coherent buffer SB { uint word[]; } s;
layout(location = 0) flat in uint prim;
layout(location = 0) out vec4 color;
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    uint pix = uint(p.y) * pc.w + uint(p.x);
    uint slot = 0xffffffffu, wserial = 0u;
    if ((pc.mode & 2u) != 0u) {
        if (subgroupElect()) wserial = atomicAdd(r.warps, 1u);
        wserial = subgroupBroadcastFirst(wserial);
    }
    beginInvocationInterlockARB();
    uint ticket = uint(gl_SampleMaskIn[0]);
    if ((pc.mode & 2u) != 0u && ((pc.mode & 4u) == 0u || pix == 0u)) slot = atomicAdd(r.nrec, 1u);   // the order the tickets arrive in
    uint t = ticket >> 16u;
    uint tile = (uint(p.y) >> 3u) * (pc.w >> 3u) + (uint(p.x) >> 3u);
    uint spins = 0u;
    if ((pc.mode & 32u) != 0u) {
        if (prim == 0u) atomicCompSwap(s.word[pix], 0xffffffffu, t);
        while ((atomicAdd(s.word[pix], 0u) & 0xffffu) != t && spins < SPIN_LIMIT) spins++;   // the ticket is 16 bits
    }
    uint v = imageLoad(counter, p).r;
    v = (pc.mode & 1u) != 0u ? v * 31u + prim + 1u : v + 1u;
    imageStore(counter, p, uvec4(v));
    memoryBarrierImage();
    memoryBarrierBuffer();
    if ((pc.mode & 32u) != 0u) atomicAdd(s.word[pix], 1u);
    endInvocationInterlockARB();
    if (spins >= SPIN_LIMIT) atomicAdd(r.giveups, 1u);
    if (slot < r.cap) r.rec[slot] = uvec4(pix | (gl_SubgroupInvocationID << 16u), prim, ticket, wserial | (uint(gl_PrimitiveID) << 12u));
    color = vec4(1.0);
}
