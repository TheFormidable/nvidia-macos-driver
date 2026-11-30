// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Round 20: writes at a mip level chosen at run time, as CoreAnimation's variable blur writes its mip chain
// (texture.write(v, coord, lod) and an imageblock slice written to the level a uniform names). Metal writes level lod;
// a storage view writes its first level only, so both roads write through the plugin's level views. The checks compute
// every texel of every level on the CPU.
#include <metal_stdlib>
using namespace metal;
struct Cell { half4 c; };

// every level of a 16x16 texture from one dispatch, the level a loop counter (levels from a buffer)
kernel void lv_loop(texture2d<half, access::write> dst [[texture(0)]], constant ushort &levels [[buffer(0)]],
                    ushort2 gid [[thread_position_in_grid]])
{
   for (ushort l = 0; l < levels; l++)
      if (gid.x < (16 >> l) && gid.y < (16 >> l))
         dst.write(half4(gid.x, gid.y, l, 7), gid, l);
}

// one level, from a uniform; the others keep what they held
kernel void lv_one(texture2d<half, access::write> dst [[texture(0)]], constant ushort &lod [[buffer(0)]],
                   ushort2 gid [[thread_position_in_grid]])
{
   dst.write(half4(gid.x, gid.y, lod, 5), gid, lod);
}

// a layer of a texture array, at a level from a uniform
kernel void lv_array(texture2d_array<float, access::write> dst [[texture(0)]], constant uint &lod [[buffer(0)]],
                     uint2 gid [[thread_position_in_grid]])
{
   dst.write(float4(gid.x, gid.y, lod, 1), gid, 1, lod);
}

// variable_blur_downsample_compute's write: the whole 4x4 imageblock of each threadgroup to the level a uniform names
kernel void lv_slice(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<half, access::write> dst [[texture(0)]],
                     constant ushort &lod [[buffer(0)]], ushort2 gid [[thread_position_in_grid]],
                     ushort2 lid [[thread_position_in_threadgroup]], ushort2 tp [[threads_per_threadgroup]],
                     ushort2 tg [[threadgroup_position_in_grid]])
{
   ib.data(lid)->c = half4(lid.x, lid.y, tg.x, tg.y);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c, tp), gid, lod);
}

// variable_blur_copy_base_mip_compute's cells: 2x2 per thread at (2 * lid - 4) | (0/1, 0/1), the coordinate built a
// lane at a time, a 16x16 slice of them to the level a uniform names
kernel void lv_lanes(imageblock<Cell, imageblock_layout_explicit> ib, texture2d<half, access::write> dst [[texture(0)]],
                     constant ushort &lod [[buffer(0)]], ushort2 lid [[thread_position_in_threadgroup]],
                     ushort2 tg [[threadgroup_position_in_grid]])
{
   for (ushort j = 0; j < 2; j++)
      for (ushort i = 0; i < 2; i++)
         ib.data(lid * 2 + ushort2(i, j))->c = half4(-1);
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   ushort2 c;
   c.x = lid.x << 1;
   c.y = lid.y << 1;
   c -= 4;
   if (c.x < 16 && c.y < 16) {
      ib.data(c)->c = half4(c.x, c.y, 1, 2);
      ushort2 r = c; r.x |= 1;
      ib.data(r)->c = half4(r.x, r.y, 1, 2);
      ushort2 d = c; d.y |= 1;
      ib.data(d)->c = half4(d.x, d.y, 1, 2);
      ushort2 e = r; e.y |= 1;
      ib.data(e)->c = half4(e.x, e.y, 1, 2);
   }
   threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
   if (lid.x == 0 && lid.y == 0)
      dst.write(ib.slice(ib.data(ushort2(0))->c, ushort2(16)), tg * 16, lod);
}
