#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Round 22, piece 1, part c of the kept-buffer port (nvk_air_to_nir.c air_k22_*): a raw buffer's byte cursors in
pointer phis and selects (RenderBox's Gradient::color stops loop, its sample_stops_binary search), the kept decision
part 1 makes for such a buffer (air_k22_kept), a helper called in a selection's header, and switches sharing a merge
side by side (accumulator_shape).

The translator makes a buffer raw when a load of another type than i8 reads through a byte GEP of it (ir/raw_buffer.rs
infer_raw_buffer_params, propagated over the calls), lowers a phi or select of its cursors to byte offsets
(emitter/pointers/phi_merge.rs emit_raw_pointer_phi, raw_select.rs emit_raw_pointer_select_index) and keeps it a
storage-buffer descriptor where an access chain's offset is data (wrapper buffer_addresses.rs kept_roots). Writes
fragment modules as LLVM text and cases.txt in run_chain.sh's form (expect other: the port decides, its KSELF line must
be SAME; refuse: it asks the translator).

    gen_cursor.py OUTDIR
"""
import os
import sys

HEAD = '''source_filename = "k22c"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx15.0.0"

%Stop = type { half, half }
'''
META = '''
!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7, !8}
!air.version = !{!10}
!air.language_version = !{!11}
!air.compile_options = !{!12, !13}
!air.fragment = !{!15}

!0 = !{i32 2, !"SDK Version", [2 x i32] [i32 15, i32 5]}
!1 = !{i32 1, !"wchar_size", i32 4}
!2 = !{i32 7, !"frame-pointer", i32 2}
!3 = !{i32 7, !"air.max_device_buffers", i32 31}
!4 = !{i32 7, !"air.max_constant_buffers", i32 31}
!5 = !{i32 7, !"air.max_threadgroup_buffers", i32 31}
!6 = !{i32 7, !"air.max_textures", i32 128}
!7 = !{i32 7, !"air.max_read_write_textures", i32 8}
!8 = !{i32 7, !"air.max_samplers", i32 16}
!10 = !{i32 2, i32 7, i32 0}
!11 = !{!"Metal", i32 3, i32 2, i32 0}
!12 = !{!"air.compile.denorms_disable"}
!13 = !{!"air.compile.fast_math_enable"}
!15 = !{ptr @fm, !16, !18}
!16 = !{!17}
!17 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!18 = !{!19, !20, !21, !22, !23}
!19 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!20 = !{i32 1, !"air.fragment_input", !"user(locn0)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!21 = !{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"w"}
!22 = !{i32 3, !"air.buffer", !"air.location_index", i32 3, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 1, !"air.arg_type_align_size", i32 1, !"air.arg_type_name", !"uchar", !"air.arg_name", !"s"}
!23 = !{i32 4, !"air.buffer", !"air.location_index", i32 4, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 1, !"air.arg_type_align_size", i32 1, !"air.arg_type_name", !"uchar", !"air.arg_name", !"c"}
'''
ENTRY = '''define <4 x float> @fm(<4 x float> %pos, <2 x float> %uv, ptr addrspace(2) noundef %w, ptr addrspace(1) noundef %s, ptr addrspace(2) noundef %c) {
  %wx = load float, ptr addrspace(2) %w, align 16
  %wi.p = getelementptr inbounds i8, ptr addrspace(2) %w, i64 4
  %wi = load i32, ptr addrspace(2) %wi.p, align 4
  %wn.p = getelementptr inbounds i8, ptr addrspace(2) %w, i64 8
  %wn = load i16, ptr addrspace(2) %wn.p, align 4
BODY
  %o0 = insertelement <4 x float> undef, float %r, i64 0
  %o = shufflevector <4 x float> %o0, <4 x float> undef, <4 x i32> zeroinitializer
  ret <4 x float> %o
}
'''


def walk(buf='s', step='%stz', merge=False, back='gep'):
    """the stops loop (blocks 0, 1, 2): a cursor through the buffer by `step` bytes, its exit read from the stops;
    `back` the back edge's value (gep: a GEP, cast: an identity bitcast of one, sel_other: a select of two cursors not
    derived from the phi); `merge` a merge phi after the loop read as stops"""
    t = 'ptr addrspace(%d)' % (1 if buf == 's' else 2)
    b = f'define internal fastcc float @walk({t} noundef %p0, float %lim, i32 %st) {{\n'
    b += '  %stz = zext i32 %st to i64\n  %go = fcmp ogt float %lim, 0.0\n  br i1 %go, label %1, label %2\n'
    b += '1:\n  %n = phi i32 [ 6, %0 ], [ %n1, %1 ]\n  %h = phi float [ 0.0, %0 ], [ %h1, %1 ]\n'
    b += f'  %p = phi {t} [ %p0, %0 ], [ %nx, %1 ]\n  %q = getelementptr inbounds i8, {t} %p, i64 {step}\n'
    if back == 'gep':
        b += f'  %nx = getelementptr inbounds i8, {t} %q, i64 0\n'
    elif back == 'cast':
        b += f'  %nx = bitcast {t} %q to {t}\n'
    elif back == 'sel_other':
        b += (f'  %o8 = getelementptr inbounds i8, {t} %p0, i64 8\n  %o16 = getelementptr inbounds i8, {t} %p0, i64 16\n'
              f'  %nx = select i1 %go, {t} %o8, {t} %o16\n')
    b += f'  %v = load half, {t} %q, align 2\n  %vf = fpext half %v to float\n'
    b += '  %h1 = fadd float %h, %vf\n  %n1 = add i32 %n, -1\n  %c1 = icmp ugt i32 %n, 1\n'
    b += '  %c2 = fcmp olt float %h1, %lim\n  %cc = and i1 %c1, %c2\n  br i1 %cc, label %1, label %2\n'
    if merge:
        b += f'2:\n  %m = phi {t} [ %p0, %0 ], [ %nx, %1 ]\n  %hm = phi float [ 0.0, %0 ], [ %h1, %1 ]\n'
        b += f'  %s1 = getelementptr inbounds %Stop, {t} %m, i64 1, i32 1\n  %sv = load half, {t} %s1, align 2\n'
        b += '  %svf = fpext half %sv to float\n  %rr = fadd float %hm, %svf\n  ret float %rr\n}\n'
    else:
        b += '2:\n  %hm = phi float [ 0.0, %0 ], [ %h1, %1 ]\n  ret float %hm\n}\n'
    return b


def search(stride='%st'):
    """sample_stops_binary: a binary search through byte cursors, the count `n0`"""
    t = 'ptr addrspace(1)'
    b = f'define internal fastcc float @search({t} noundef %p0, i16 %n0, half %t, i32 %st) {{\n'
    b += '  %go = icmp sgt i16 %n0, 1\n  br i1 %go, label %1, label %2\n'
    b += f'1:\n  %n = phi i16 [ %n0, %0 ], [ %n2, %1 ]\n  %p = phi {t} [ %p0, %0 ], [ %np, %1 ]\n'
    b += f'  %mid = lshr i16 %n, 1\n  %midz = zext i16 %mid to i32\n  %off = mul nuw nsw i32 %midz, {stride}\n'
    b += f'  %offz = zext i32 %off to i64\n  %q = getelementptr inbounds i8, {t} %p, i64 %offz\n'
    b += f'  %v = load half, {t} %q, align 2\n  %d = fsub half %v, %t\n  %left = fcmp ogt half %d, 0xH0000\n'
    b += f'  %np = select i1 %left, {t} %p, {t} %q\n'
    b += '  %rest = sub nsw i16 %n, %mid\n  %n2 = select i1 %left, i16 %mid, i16 %rest\n'
    b += '  %more = icmp sgt i16 %n2, 1\n  br i1 %more, label %1, label %2\n'
    b += f'2:\n  %m = phi {t} [ %p0, %0 ], [ %np, %1 ]\n  %mv = load half, {t} %m, align 2\n'
    b += '  %r = fpext half %mv to float\n  ret float %r\n}\n'
    return b


SHAPE = '''define internal fastcc float @shape(i32 %m, float %x) {
  %k = lshr i32 %m, 6
  %k3 = and i32 %k, 3
  switch i32 %k3, label %8 [
    i32 1, label %1
    i32 2, label %4
  ]
1:
  %b1 = and i32 %m, 1024
  %c1 = icmp eq i32 %b1, 0
  br i1 %c1, label %2, label %3
2:
  %va = fmul float %x, 2.0
  br label %8
3:
  %vb = fadd float %x, 1.0
  br label %8
4:
  %j = lshr i32 %m, 8
  %j3 = and i32 %j, 3
  switch i32 %j3, label %8 [
    i32 0, label %5
    i32 1, label %6
    i32 2, label %7
  ]
5:
  %v0 = fmul float %x, 0.5
  br label %8
6:
  %v1 = fadd float %x, 0.5
  br label %8
7:
  %v2 = fadd float %x, -0.5
  br label %8
8:
  %r = phi float [ %va, %2 ], [ %vb, %3 ], [ %x, %0 ], [ %v0, %5 ], [ %v1, %6 ], [ %v2, %7 ], [ 0.0, %4 ]
  ret float %r
}
'''


def module(body, helpers):
    return HEAD + ENTRY.replace('BODY', body) + helpers + META


CASES = [
    # decided: not kept, the cursor's step a constant the caller passes (the helper's parameter), a merge phi read
    ('walk_const', 'other', module('  %r = tail call fastcc float @walk(ptr addrspace(1) %s, float %wx, i32 4)', walk())),
    ('walk_merge', 'other', module('  %r = tail call fastcc float @walk(ptr addrspace(1) %s, float %wx, i32 4)',
                                   walk(merge=True))),
    ('walk_cast', 'other', module('  %r = tail call fastcc float @walk(ptr addrspace(1) %s, float %wx, i32 8)',
                                  walk(back='cast', merge=True))),
    ('walk_const_cbuf', 'other', module('  %r = tail call fastcc float @walk(ptr addrspace(2) %c, float %wx, i32 4)',
                                        walk(buf='c', merge=True))),
    # decided: kept, the step read from a buffer (data in every offset), the binary search's count read from one
    ('walk_data', 'other', module('  %r = tail call fastcc float @walk(ptr addrspace(1) %s, float %wx, i32 %wi)',
                                  walk(merge=True))),
    ('search', 'other', module('  %th = fptrunc float %wx to half\n'
                               '  %r = tail call fastcc float @search(ptr addrspace(1) %s, i16 %wn, half %th, i32 4)',
                               search())),
    ('search8', 'other', module('  %th = fptrunc float %wx to half\n'
                                '  %r = tail call fastcc float @search(ptr addrspace(1) %s, i16 %wn, half %th, i32 8)',
                                search())),
    # decided: a helper with branches called in a selection's header, and switches sharing a merge side by side
    ('header_call', 'other', module('  %x1 = tail call fastcc float @shape(i32 %wi, float %wx)\n'
                                    '  %pos.x = extractelement <4 x float> %pos, i64 0\n'
                                    '  %hc = fcmp ogt float %pos.x, 1.0e6\n  br i1 %hc, label %1, label %2\n'
                                    '1:\n  br label %2\n2:\n'
                                    '  %r = tail call fastcc float @walk(ptr addrspace(1) %s, float %x1, i32 4)',
                                    walk() + SHAPE)),
    # refused: a phi of a GEP of the buffer and of another (two roots), a back edge's select of two cursors not derived
    # from the phi, a buffer the emitter does not surely bind raw (a phi of typed GEPs only)
    ('two_roots', 'refuse', module('  %r = tail call fastcc float @two(ptr addrspace(1) %s, ptr addrspace(2) %c, float %wx)',
                                   '''define internal fastcc float @two(ptr addrspace(1) noundef %p0, ptr addrspace(2) %p1, float %lim) {
  %go = fcmp ogt float %lim, 0.0
  %b = getelementptr inbounds i8, ptr addrspace(1) %p0, i64 2
  %bv = load half, ptr addrspace(1) %b, align 2
  br i1 %go, label %1, label %2
1:
  %qa = getelementptr inbounds i8, ptr addrspace(1) %p0, i64 4
  br label %3
2:
  %qb = addrspacecast ptr addrspace(2) %p1 to ptr addrspace(1)
  br label %3
3:
  %p = phi ptr addrspace(1) [ %qa, %1 ], [ %qb, %2 ]
  %v = load half, ptr addrspace(1) %p, align 2
  %v2 = fadd half %v, %bv
  %r = fpext half %v2 to float
  ret float %r
}
''')),
    ('sel_other', 'refuse', module('  %r = tail call fastcc float @walk(ptr addrspace(1) %s, float %wx, i32 4)',
                                   walk(back='sel_other', merge=True))),
    ('typed_phi', 'refuse', module('  %r = tail call fastcc float @typed(ptr addrspace(1) %s, float %wx, i32 %wi)',
                                   '''define internal fastcc float @typed(ptr addrspace(1) noundef %p0, float %lim, i32 %i) {
  %iz = zext i32 %i to i64
  br label %1
1:
  %n = phi i32 [ 4, %0 ], [ %n1, %1 ]
  %p = phi ptr addrspace(1) [ %p0, %0 ], [ %q, %1 ]
  %q = getelementptr inbounds half, ptr addrspace(1) %p, i64 %iz
  %n1 = add i32 %n, -1
  %c = icmp ugt i32 %n, 1
  br i1 %c, label %1, label %2
2:
  %v = load half, ptr addrspace(1) %q, align 2
  %r = fpext half %v to float
  ret float %r
}
''')),
    # refused: the cursor passed to a helper, a pointer read from memory in the module
    ('cursor_call', 'refuse', module('  %r = tail call fastcc float @pass(ptr addrspace(1) %s, float %wx)',
                                     '''define internal fastcc float @pass(ptr addrspace(1) noundef %p0, float %lim) {
  %go = fcmp ogt float %lim, 0.0
  %b = getelementptr inbounds i8, ptr addrspace(1) %p0, i64 2
  %bv = load half, ptr addrspace(1) %b, align 2
  br i1 %go, label %1, label %2
1:
  %qa = getelementptr inbounds i8, ptr addrspace(1) %p0, i64 4
  br label %2
2:
  %p = phi ptr addrspace(1) [ %qa, %1 ], [ %p0, %0 ]
  %r0 = tail call fastcc float @rd(ptr addrspace(1) %p)
  %bf = fpext half %bv to float
  %r = fadd float %r0, %bf
  ret float %r
}
define internal fastcc float @rd(ptr addrspace(1) noundef %p) {
  %v = load half, ptr addrspace(1) %p, align 2
  %r = fpext half %v to float
  ret float %r
}
''')),
    ('ptr_load', 'refuse', module('  %pp = load ptr addrspace(1), ptr addrspace(2) %c, align 8\n'
                                  '  %r0 = tail call fastcc float @walk(ptr addrspace(1) %s, float %wx, i32 4)\n'
                                  '  %pv = load float, ptr addrspace(1) %pp, align 4\n  %r = fadd float %r0, %pv',
                                  walk(merge=True))),
]


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'cases.txt'), 'w') as cases:
        for name, expect, text in CASES:
            path = os.path.join(out, 'cursor_%s.ll' % name)
            with open(path, 'w') as f:
                f.write(text)
            cases.write('%s\t%s\t0\t-\n' % (path, expect))


if __name__ == '__main__':
    main()
