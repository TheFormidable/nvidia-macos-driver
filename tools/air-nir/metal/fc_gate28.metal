// NullMoth NVIDIA driver for macOS
// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// fc_gate28.metal (round 28): VideoToolbox's transfer-session shape in our own words. A buffer argument gated by a
// program-scope constant that the module's static initializer computes from a function constant (defined or not:
// is_function_constant_defined) or a pixel format's class a switch picks, and a mode from another; a texture gated
// the same way. Made without constants the gate reads false and the buffer and the texture are absent; until round 27 the frontend gave no reflection of such a function at
// newFunctionWithName: (the plugin then asked the translator's) because it read the translator's gate value only from a
// specialized text.
#include <metal_stdlib>
using namespace metal;

constant uint k28_fourcc_real [[function_constant(11)]];
static uint k28_kind_of(uint c)
{
   switch (c) {   /* a switch in the static initializer, as the transfer session's pixel-format tables are */
   case 0x34323076u: return 1u;
   case 0x34323066u: return 2u;
   case 0x78343230u: return 2u;
   case 0x42475241u: return 5u;
   case 0x52474241u: return 6u;
   case 0x6c313030u: return 9u;
   default: return 0u;
   }
}
constant uint k28_kind = k28_kind_of(is_function_constant_defined(k28_fourcc_real) ? k28_fourcc_real : 0u);
constant bool k28_hp_real [[function_constant(9)]];
constant bool k28_hp = is_function_constant_defined(k28_hp_real) ? k28_hp_real : k28_kind == 2u;
constant uint k28_slot_real [[function_constant(12)]];
constant uint k28_tex_slot = is_function_constant_defined(k28_slot_real) ? k28_slot_real : 2u + k28_kind;   /* its slot from them too */
constant uint k28_mode_real [[function_constant(10)]];
constant uint k28_mode = is_function_constant_defined(k28_mode_real) ? (k28_mode_real > 4u ? k28_mode_real - 4u : k28_mode_real + 7u) : 3u;

kernel void fc_gate28(device uint *out [[buffer(0)]], device const uint *extra [[buffer(1), function_constant(k28_hp)]],
                      texture2d<uint, access::read> tex [[texture(k28_tex_slot), function_constant(k28_hp)]],
                      uint i [[thread_position_in_grid]])
{
   uint v = i * 3u + k28_mode;
   if (k28_hp)
      v += extra[i] + tex.read(uint2(i & 3u, 0u)).x;
   out[i] = v;
}
