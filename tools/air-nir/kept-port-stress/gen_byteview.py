#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Round 22, piece 3 of the kept-buffer port (nvk_air_to_nir.c air_pre_sure_data, air_post_sure_data,
air_pre_byte_view_load): a buffer read through byte GEPs as values of other types, as the mesh pipeline's generated
vertex function m2v_mesh_vs reads its buffer 30.

The translator makes such a buffer raw (ir/raw_buffer.rs infer_raw_buffer_params: a load of a type other than i8
through a byte GEP of the argument, byte_reinterpret_roots), the word array struct { uint[] }, and keeps it a
storage-buffer descriptor when an access chain's index is data (wrapper buffer_addresses.rs data_dependent: every IdRef
operand followed, an OpSelect's condition and values among them). Writes vertex modules as LLVM text and cases.txt
in run_chain.sh's form (expect other: the port decides, its KSELF line must be SAME; refuse: it asks the translator).

    gen_byteview.py OUTDIR
"""
import os
import sys

HEAD = '''target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64_v28-apple-macosx26.0.0"

'''
META = '''
!air.vertex = !{!0}
!0 = !{<{ <4 x float>, %s }> (i32, i8 addrspace(1)*)* @bv_vs, !1, !2}
!1 = !{!6, !7}
!2 = !{!3, !4}
!3 = !{i32 0, !"air.vertex_id", !"air.arg_type_name", !"uint", !"air.arg_name", !"vid"}
!4 = !{i32 1, !"air.buffer", !"air.location_index", i32 30, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 1, !"air.arg_type_align_size", i32 1, !"air.arg_type_name", !"uchar", !"air.arg_name", !"bv_in"}
!6 = !{!"air.position", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!7 = !{!"air.vertex_output", !"user(locn0)", !"air.arg_type_name", !"%s", !"air.arg_name", !"a0"}
!air.version = !{!8}
!air.language_version = !{!9}
!8 = !{i32 2, i32 8, i32 0}
!9 = !{!"Metal", i32 4, i32 0, i32 0}
'''


def load(name, off, ty):
    return ('  %%%s.a = getelementptr inbounds i8, i8 addrspace(1)* %%1, i32 %s\n'
            '  %%%s.p = bitcast i8 addrspace(1)* %%%s.a to %s addrspace(1)*\n'
            '  %%%s = load %s, %s addrspace(1)* %%%s.p, align 4\n') % (name, off, name, name, ty, name, ty, ty, name)


def module(attr_ty, attr_name, index='select', attr_load=None, extra=''):
    """the vertex function: a count and an index read from the buffer, the vertex's offset from the index (through a
    select on a comparison of them, as m2v_mesh_vs), its position and one attribute read at that offset"""
    b = '  %m.blk = mul i32 %0, 64\n'
    b += load('m.cnt', '%m.blk', 'i32')
    b += '  %m.io = add i32 %m.blk, 4\n' + load('m.idx', '%m.io', 'i32')
    b += '  %m.ok = icmp ult i32 %m.idx, %m.cnt\n'
    if index == 'select':
        b += '  %m.lv = select i1 %m.ok, i32 %m.idx, i32 0\n'
    elif index == 'cond_only':
        b += '  %m.lv = select i1 %m.ok, i32 3, i32 1\n'
    elif index == 'none':
        b += '  %m.lv = select i1 true, i32 2, i32 0\n'
    b += '  %m.vo = mul i32 %m.lv, 32\n  %m.vb = add i32 %m.vo, 16\n'
    b += load('m.pos', '%m.vb', '<4 x float>')
    b += '  %m.ao = add i32 %m.vb, 16\n' + (attr_load or load('m.a0', '%m.ao', attr_ty))
    b += extra
    ret = '<{ <4 x float>, %s }>' % attr_ty
    b += '  %%m.s0 = insertvalue %s undef, <4 x float> %%m.pos, 0\n' % ret
    b += '  %%m.s1 = insertvalue %s %%m.s0, %s %%m.a0, 1\n  ret %s %%m.s1\n}\n' % (ret, attr_ty, ret)
    return HEAD + 'define %s @bv_vs(i32 noundef %%0, i8 addrspace(1)* noundef readonly %%1) {\n' % ret + b + \
        META % (attr_ty, attr_name)


CASES = [
    # decided: the index's data through a select (its value, or its condition), loads of 16- and 32-bit components
    ('half4', 'other', module('<4 x half>', 'half4')),
    ('float', 'other', module('float', 'float')),
    ('half', 'other', module('half', 'half')),
    ('short2', 'other', module('<2 x i16>', 'short2')),
    ('uint4', 'other', module('<4 x i32>', 'uint4')),
    ('cond_only', 'other', module('<4 x half>', 'half4', index='cond_only')),
    # refused: no data in the index (the round 12 rule is not sure the buffer is kept), a byte load, a 64-bit load
    ('no_data', 'refuse', module('<4 x half>', 'half4', index='none')),
    ('byte_load', 'refuse', module('i8', 'uchar')),
    ('long_load', 'refuse', module('i64', 'ulong')),
]


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'cases.txt'), 'w') as cases:
        for name, expect, text in CASES:
            path = os.path.join(out, 'byteview_%s.ll' % name)
            with open(path, 'w') as f:
                f.write(text)
            cases.write('%s\t%s\t0\t-\n' % (path, expect))


if __name__ == '__main__':
    main()
