// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 20: explicit imageblocks in kernels, as the translator stages them (the cells in threadgroup memory, or a
// thread's own when one coordinate names them all and nothing writes a slice) and as Metal writes a slice: every cell
// of it, the whole imageblock or the size given, to the texture from the one thread that calls the write. The checks
// compute every texel on the CPU from those semantics.
#include <metal_stdlib>
using namespace metal;
struct Cell { half4 c; };
struct UCell { ushort4 c; };

// the whole imageblock, without [[threads_per_threadgroup]] (before round 20 the translator wrote a 64x1 strip)
kernel void ib_whole_nt(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<half, access::write> dst [[texture(0)]],
                        ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c), tg * 8);
}

// ... with it: threads_per_threadgroup times the lane scales (native/emitter whole_imageblock_extent)
kernel void ib_whole_t(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<half, access::write> dst [[texture(0)]],
                       ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]],
                       ushort2 tp [[threads_per_threadgroup]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c), tg * tp);
}

// 2x2 cells per thread: the tile twice the threadgroup each way (cell scale 2)
kernel void ib_scale2(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<half, access::write> dst [[texture(0)]],
                      ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]],
                      ushort2 tp [[threads_per_threadgroup]])
{
   for (ushort j = 0; j < 2; j++)
      for (ushort i = 0; i < 2; i++) {
         ushort2 p = lid * 2 + ushort2(i, j);
         ib.data(p)->c = half4(p.x, p.y, tg.x, tg.y);
      }
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c), tg * tp * 2);
}

// a 4x3 slice at an offset: the rest of the texture keeps what it held
kernel void ib_region(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<half, access::write> dst [[texture(0)]],
                      ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c, ushort2(4, 3)), tg * 8 + ushort2(1, 2));
}

// a slice whose size a buffer gives
kernel void ib_rtsize(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<half, access::write> dst [[texture(0)]],
                      constant ushort2 &sz [[buffer(0)]], ushort2 lid [[thread_position_in_threadgroup]],
                      ushort2 tg [[threadgroup_position_in_grid]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c, sz), tg * 8);
}

// half cells to a float texture
kernel void ib_widen(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<float, access::write> dst [[texture(0)]],
                     ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y) * 0.25h - 0.5h;
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c), tg * 8);
}

// a layer of a texture array
kernel void ib_layer(imageblock<Cell, imageblock_layout_explicit> ib, texture2d_array<half, access::write> dst [[texture(0)]],
                     ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c), tg * 8, tg.x);
}

// integer cells to an integer texture
kernel void ib_uint(imageblock<UCell, imageblock_layout_explicit> ib, texture2d<ushort, access::write> dst [[texture(0)]],
                    ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]])
{
   ib.data(lid)->c = ushort4(lid.x, lid.y, tg.x, tg.y + 7);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c), tg * 8);
}

// no slice write, two coordinates: the neighbour's cell after the barrier
kernel void ib_cross(imageblock<Cell, imageblock_layout_explicit> ib, device float4 *out [[buffer(0)]],
                     ushort2 lid [[thread_position_in_threadgroup]], ushort2 tg [[threadgroup_position_in_grid]],
                     uint2 gid [[thread_position_in_grid]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   out[gid.y * 16 + gid.x] = float4(ib.data(lid ^ ushort2(1, 0))->c);
}

// one coordinate, no slice write: a thread's own cell
kernel void ib_own(imageblock<Cell, imageblock_layout_explicit> ib, device float4 *out [[buffer(0)]],
                   ushort2 lid [[thread_position_in_threadgroup]], uint2 gid [[thread_position_in_grid]])
{
   ib.data(lid)->c = half4(gid.x, gid.y, 1, 2);
   out[gid.y * 16 + gid.x] = float4(ib.data(lid)->c) + 1.0f;
}
