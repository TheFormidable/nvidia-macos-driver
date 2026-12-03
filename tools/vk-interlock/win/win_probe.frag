#version 450
// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// tools/vk-interlock/win (round 24): one read-modify-write of a counter word per fragment, built for each interlock mode
// (gen_win_spv.sh): -DLOCK=pixel_interlock_ordered, pixel_interlock_unordered, sample_interlock_ordered,
// sample_interlock_unordered, shading_rate_interlock_ordered, or no LOCK (bare). mode bits (push constant):
//   1    the write is v * 31 + prim + 1 (right only in primitive order), else v + 1 (right in any order)
//   2    record every fragment: rec[i] = (pixel | sample << 16, prim, the order it entered the critical section in,
//        gl_SampleMaskIn[0]); i taken by an atomic inside the section
//   64   the quad probe: the word is the pixel's 2x2 quad's (one per quad), not the pixel's
//   128  the tile probe: the word is the pixel's t x t tile's (t = pc.tile)
//   256  the sample probe (a multisampled target, sample shading): only the sample prim % 4 of each fragment writes, to
//        the pixel's word; every sample enters the section
// The words: c.word[index] (std430, coherent), cleared by the host before every run.
#ifdef LOCK
#extension GL_ARB_fragment_shader_interlock : require
#ifdef SHADING_RATE
#extension GL_NV_shading_rate_image : require
#endif
layout(LOCK) in;
#endif
layout(push_constant) uniform PC { uint mode; uint n; uint w; uint h; uint tile; } pc;
layout(set = 0, binding = 0, std430) coherent buffer C { uint word[]; } c;
layout(set = 0, binding = 3, std430) buffer RB { uint nrec; uint pad0; uint pad1; uint cap; uvec4 rec[]; } r;
layout(location = 0) flat in uint prim;
layout(location = 0) out vec4 color;
void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    uint x = uint(p.x), y = uint(p.y), pix = y * pc.w + x;
    uint index = pix;
    if ((pc.mode & 64u) != 0u)
        index = (y >> 1u) * (pc.w >> 1u) + (x >> 1u);
    else if ((pc.mode & 128u) != 0u)
        index = (y / pc.tile) * (pc.w / pc.tile) + x / pc.tile;
    uint sample_id = (pc.mode & 256u) != 0u ? uint(gl_SampleID) : 0u;
    bool writes = (pc.mode & 256u) == 0u || sample_id == prim % 4u;
    uint slot = 0xffffffffu;
#ifdef LOCK
    beginInvocationInterlockARB();
#endif
    if ((pc.mode & 2u) != 0u) slot = atomicAdd(r.nrec, 1u);
    if (writes) {
        uint v = c.word[index];
        v = (pc.mode & 1u) != 0u ? v * 31u + prim + 1u : v + 1u;
        c.word[index] = v;
    }
    memoryBarrierBuffer();
#ifdef LOCK
    endInvocationInterlockARB();
#endif
    if (slot < r.cap) r.rec[slot] = uvec4(pix | (sample_id << 16u), prim, slot, uint(gl_SampleMaskIn[0]));
    color = vec4(1.0);
}
