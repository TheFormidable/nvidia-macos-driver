#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Round 23, piece 1 of the kept-buffer port (nvk_air_to_nir.c air_k23_*): a buffer whose block, as the translator types
it (passes/stage_input/mod.rs, the "buffer" role), holds no runtime array, so the translator's wrapper never keeps it
(wrapper buffer_addresses.rs kept_roots, holds_runtime_array), however data indexes it: RenderBox's Tables (a structure
of two arrays of 4096 halves, one picked by a select, indexed with a colour's bits).

The decided modules ("other": the port decides, its KSELF line must be SAME, and tools/air-nir/k23_block_check.py on
the same run finds the translator's block the port's), and one module per rule that would make the block another
("refuse": the port asks the translator): a byte GEP read as another type and two GEP source types (raw,
ir/raw_buffer.rs infer_raw_buffer_params), a first index other than 0 (BufWrap::RecordArray), a zero-length array (an
OpTypeRuntimeArray), two pointees over the calls (infer_call_connected_raw_buffer_params), a scalar pointee
(BufWrap::Collapsed), a pointer in the structure, a load wider than the member it reads (the emitter's
cross_member_widening_load_roots), a pointer select the entry passes to a helper (inline_pointer_select_consumers), and
the uses the port does not follow (a store, a phi, a memcpy, a load of the parameter itself, a GEP of it passed to a
helper, a vector load).
Piece 2 (air_k23_handle_aliases): the tex_* modules pass the entry's texture and sampler to helpers that sample them
(RenderBox's alpha_effect), beside the same structure: decided where every call passes one argument to the parameter,
refused where two textures reach it, or a handle is compared or given to an AIR call that is no sample or read.

    gen_tables.py OUTDIR
"""
import os
import sys

HEAD = '''source_filename = "k23t"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx15.0.0"

%Tab = type { [64 x half], [64 x half] }
%Rec = type { [8 x %Pair], i32 }
%Pair = type { half, float }
%Tab2 = type { [64 x half], [64 x half] }
%Zero = type { i32, [0 x half] }
%PtrS = type { ptr addrspace(1), [4 x half] }
%Sm = type { half, half }
%Sw = type { [8 x %Sm] }
'''


def meta(tab_name='RB::Shader::Tables', size=256, info=True):
    tinfo = ', !"air.struct_type_info", !24' if info else ''
    return f'''
!llvm.module.flags = !{{!0, !1, !2, !3, !4, !5, !6, !7, !8}}
!air.version = !{{!10}}
!air.language_version = !{{!11}}
!air.compile_options = !{{!12, !13}}
!air.fragment = !{{!15}}

!0 = !{{i32 2, !"SDK Version", [2 x i32] [i32 15, i32 5]}}
!1 = !{{i32 1, !"wchar_size", i32 4}}
!2 = !{{i32 7, !"frame-pointer", i32 2}}
!3 = !{{i32 7, !"air.max_device_buffers", i32 31}}
!4 = !{{i32 7, !"air.max_constant_buffers", i32 31}}
!5 = !{{i32 7, !"air.max_threadgroup_buffers", i32 31}}
!6 = !{{i32 7, !"air.max_textures", i32 128}}
!7 = !{{i32 7, !"air.max_read_write_textures", i32 8}}
!8 = !{{i32 7, !"air.max_samplers", i32 16}}
!10 = !{{i32 2, i32 7, i32 0}}
!11 = !{{!"Metal", i32 3, i32 2, i32 0}}
!12 = !{{!"air.compile.denorms_disable"}}
!13 = !{{!"air.compile.fast_math_enable"}}
!15 = !{{ptr @fm, !16, !18}}
!16 = !{{!17}}
!17 = !{{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}}
!18 = !{{!19, !20, !21, !23}}
!19 = !{{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}}
!20 = !{{i32 1, !"air.fragment_input", !"user(locn0)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}}
!21 = !{{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"uint4", !"air.arg_name", !"w"}}
!23 = !{{i32 3, !"air.buffer", !"air.location_index", i32 4, i32 1, !"air.read", !"air.address_space", i32 1{tinfo}, !"air.arg_type_size", i32 {size}, !"air.arg_type_align_size", i32 2, !"air.arg_type_name", !"{tab_name}", !"air.arg_name", !"tables"}}
!24 = !{{i32 0, i32 2, i32 64, !"half", !"a", i32 128, i32 2, i32 64, !"half", !"b"}}
'''


def module(body, helpers='', **kw):
    """the entry: %ix (i64) and %c (i1) read from buffer 0 (data), the body leaves a float %r"""
    entry = '''define <4 x float> @fm(<4 x float> %pos, <2 x float> %uv, ptr addrspace(2) noundef %w, ptr addrspace(1) noundef %t) {
  %wi = load i32, ptr addrspace(2) %w, align 16
  %wm = and i32 %wi, 63
  %ix = zext i32 %wm to i64
  %wc.p = getelementptr inbounds i8, ptr addrspace(2) %w, i64 4
  %wc = load i32, ptr addrspace(2) %wc.p, align 4
  %c = icmp eq i32 %wc, 0
BODY
  %o0 = insertelement <4 x float> undef, float %r, i64 0
  %o = shufflevector <4 x float> %o0, <4 x float> undef, <4 x i32> zeroinitializer
  ret <4 x float> %o
}
'''.replace('BODY', body)
    return HEAD + entry + helpers + meta(**kw)


def module_tex(body, helpers=''):
    """module(), the entry also taking two textures (%tx, %ty) and a sampler (%sm)"""
    text = module(body, helpers)
    text = text.replace('ptr addrspace(1) noundef %t) {',
                        'ptr addrspace(1) noundef %t, ptr addrspace(1) %tx, ptr addrspace(1) %ty, ptr addrspace(2) %sm) {')
    text = text.replace('!18 = !{!19, !20, !21, !23}', '!18 = !{!19, !20, !21, !23, !25, !26, !27}')
    text += ('!25 = !{i32 4, !"air.texture", !"air.location_index", i32 0, i32 1, !"air.sample", !"air.arg_type_name", '
             '!"texture2d<half, sample>", !"air.arg_name", !"tx"}\n'
             '!26 = !{i32 5, !"air.texture", !"air.location_index", i32 1, i32 1, !"air.sample", !"air.arg_type_name", '
             '!"texture2d<half, sample>", !"air.arg_name", !"ty"}\n'
             '!27 = !{i32 6, !"air.sampler", !"air.location_index", i32 0, i32 1, !"air.arg_type_name", !"sampler", '
             '!"air.arg_name", !"sm"}\n')
    return text.replace('target triple = "air64-apple-macosx15.0.0"\n', 'target triple = "air64-apple-macosx15.0.0"\n\n'
                        'declare { <4 x half>, i8 } @air.sample_texture_2d.v4f16(ptr addrspace(1), ptr addrspace(2), '
                        '<2 x float>, i1, <2 x i32>, i1, float, float, i32)\n'
                        'declare i32 @air.get_num_mip_levels_texture_2d(ptr addrspace(1))\n', 1)


SAMPLE = '''define internal fastcc float @effect(ptr addrspace(1) %x, ptr addrspace(2) %s, <2 x float> %uv) {
  %v = tail call { <4 x half>, i8 } @air.sample_texture_2d.v4f16(ptr addrspace(1) %x, ptr addrspace(2) %s, <2 x float> %uv, i1 true, <2 x i32> zeroinitializer, i1 false, float 0.0, float 0.0, i32 0)
  %c = extractvalue { <4 x half>, i8 } %v, 0
  %h = extractelement <4 x half> %c, i64 0
  %f = fpext half %h to float
  ret float %f
}
'''


# RenderBox's Gradient::color_out shape: a select of the two arrays, indexed with data
COLOR_OUT = '''define internal fastcc float @color_out(ptr addrspace(1) noundef %p, i1 %c, i64 %ix) {
  %a1 = getelementptr inbounds %Tab, ptr addrspace(1) %p, i64 0, i32 1
  %a0 = getelementptr inbounds %Tab, ptr addrspace(1) %p, i64 0, i32 0
  %s = select i1 %c, ptr addrspace(1) %a0, ptr addrspace(1) %a1
  %e = getelementptr inbounds [64 x half], ptr addrspace(1) %s, i64 0, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %f = fpext half %h to float
  ret float %f
}
'''
CALL_OUT = '  %r = tail call fastcc float @color_out(ptr addrspace(1) %t, i1 %c, i64 %ix)'
TEX_OUT = CALL_OUT.replace('%r = ', '%r0 = ')

CASES = [
    # decided: the block a structure of fixed arrays, never kept
    ('select', 'other', module(CALL_OUT, COLOR_OUT)),
    ('select_noinfo', 'other', module(CALL_OUT, COLOR_OUT, info=False)),
    ('direct', 'other', module('''  %e = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %r = fpext half %h to float''')),
    ('nested', 'other', module('''  %e = getelementptr inbounds %Rec, ptr addrspace(1) %t, i64 0, i32 0, i64 %ix, i32 1
  %r = load float, ptr addrspace(1) %e, align 4''', tab_name='Rec', size=68, info=False)),
    ('two_helpers', 'other', module(CALL_OUT + '''
  %r1 = tail call fastcc float @first(ptr addrspace(1) %t, i64 %ix)
  %r2 = fadd float %r, %r1''', COLOR_OUT + '''define internal fastcc float @first(ptr addrspace(1) noundef %p, i64 %ix) {
  %e = getelementptr inbounds %Tab, ptr addrspace(1) %p, i64 0, i32 0, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %f = fpext half %h to float
  ret float %f
}
''')),
    ('chain', 'other', module('  %r = tail call fastcc float @outer(ptr addrspace(1) %t, i1 %c, i64 %ix)',
                              COLOR_OUT + '''define internal fastcc float @outer(ptr addrspace(1) noundef %q, i1 %c, i64 %ix) {
  %v = tail call fastcc float @color_out(ptr addrspace(1) %q, i1 %c, i64 %ix)
  %f = fmul float %v, 2.0
  ret float %f
}
''')),
    # refused: rules that make the block another
    ('byte_gep', 'refuse', module(CALL_OUT + '''
  %r1 = tail call fastcc float @bytes(ptr addrspace(1) %t, i64 %ix)
  %r2 = fadd float %r, %r1''', COLOR_OUT + '''define internal fastcc float @bytes(ptr addrspace(1) noundef %p, i64 %ix) {
  %b = getelementptr inbounds i8, ptr addrspace(1) %p, i64 %ix
  %h = load half, ptr addrspace(1) %b, align 2
  %f = fpext half %h to float
  ret float %f
}
''')),
    ('two_sources', 'refuse', module('''  %a = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1
  %e = getelementptr inbounds [64 x half], ptr addrspace(1) %a, i64 0, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %r = fpext half %h to float''')),
    ('record_array', 'refuse', module('''  %e = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 %ix, i32 1, i64 3
  %h = load half, ptr addrspace(1) %e, align 2
  %r = fpext half %h to float''')),
    ('zero_len', 'refuse', module('''  %e = getelementptr inbounds %Zero, ptr addrspace(1) %t, i64 0, i32 1, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %r = fpext half %h to float''', tab_name='Zero', size=4, info=False)),
    ('two_pointees', 'refuse', module(CALL_OUT + '''
  %r1 = tail call fastcc float @other(ptr addrspace(1) %t, i64 %ix)
  %r2 = fadd float %r, %r1''', COLOR_OUT + '''define internal fastcc float @other(ptr addrspace(1) noundef %p, i64 %ix) {
  %e = getelementptr inbounds %Tab2, ptr addrspace(1) %p, i64 0, i32 0, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %f = fpext half %h to float
  ret float %f
}
''')),
    ('scalar', 'refuse', module('''  %e = getelementptr inbounds half, ptr addrspace(1) %t, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %r = fpext half %h to float''', tab_name='half', size=2, info=False)),
    ('pointer_member', 'refuse', module('''  %e = getelementptr inbounds %PtrS, ptr addrspace(1) %t, i64 0, i32 1, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %r = fpext half %h to float''', tab_name='PtrS', size=16, info=False)),
    ('widening', 'refuse', module('''  %e = getelementptr inbounds %Sw, ptr addrspace(1) %t, i64 0, i32 0, i64 %ix, i32 0
  %r = load float, ptr addrspace(1) %e, align 4''', tab_name='Sw', size=32, info=False)),
    ('select_to_helper', 'refuse', module('''  %a1 = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1
  %a0 = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 0
  %s = select i1 %c, ptr addrspace(1) %a0, ptr addrspace(1) %a1
  %r = tail call fastcc float @rd(ptr addrspace(1) %s, i64 %ix)''', '''define internal fastcc float @rd(ptr addrspace(1) noundef %p, i64 %ix) {
  %e = getelementptr inbounds [64 x half], ptr addrspace(1) %p, i64 0, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %f = fpext half %h to float
  ret float %f
}
''')),
    ('store', 'refuse', module('''  %e = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %d = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 0, i64 0
  store half %h, ptr addrspace(1) %d, align 2
  %r = fpext half %h to float''')),
    ('phi', 'refuse', module('''  %a1 = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1
  %a0 = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 0
  br i1 %c, label %1, label %2
1:
  br label %2
2:
  %s = phi ptr addrspace(1) [ %a0, %1 ], [ %a1, %0 ]
  %e = getelementptr inbounds [64 x half], ptr addrspace(1) %s, i64 0, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %r = fpext half %h to float''')),
    ('load_param', 'refuse', module('''  %h0 = load half, ptr addrspace(1) %t, align 2
  %e = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %hs = fadd half %h, %h0
  %r = fpext half %hs to float''')),
    ('gep_to_helper', 'refuse', module('''  %a = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1
  %r = tail call fastcc float @rd(ptr addrspace(1) %a, i64 %ix)''', '''define internal fastcc float @rd(ptr addrspace(1) noundef %p, i64 %ix) {
  %e = getelementptr inbounds [64 x half], ptr addrspace(1) %p, i64 0, i64 %ix
  %h = load half, ptr addrspace(1) %e, align 2
  %f = fpext half %h to float
  ret float %f
}
''')),
    ('vector_load', 'refuse', module('''  %e = getelementptr inbounds %Tab, ptr addrspace(1) %t, i64 0, i32 1, i64 %ix
  %v = load <2 x half>, ptr addrspace(1) %e, align 4
  %h = extractelement <2 x half> %v, i64 0
  %r = fpext half %h to float''')),
    # piece 2: textures and samplers passed to helpers (air_k23_handle_aliases)
    ('tex_helper', 'other', module_tex(TEX_OUT + '''
  %r1 = tail call fastcc float @effect(ptr addrspace(1) %tx, ptr addrspace(2) %sm, <2 x float> %uv)
  %r = fadd float %r0, %r1''', COLOR_OUT + SAMPLE)),
    ('tex_chain', 'other', module_tex(TEX_OUT + '''
  %r1 = tail call fastcc float @mid(ptr addrspace(1) %tx, ptr addrspace(2) %sm, <2 x float> %uv)
  %r = fadd float %r0, %r1''', COLOR_OUT + SAMPLE + '''define internal fastcc float @mid(ptr addrspace(1) %x, ptr addrspace(2) %s, <2 x float> %uv) {
  %a = tail call fastcc float @effect(ptr addrspace(1) %x, ptr addrspace(2) %s, <2 x float> %uv)
  %b = fmul float %a, 0.5
  ret float %b
}
''')),
    ('tex_twice', 'other', module_tex(TEX_OUT + '''
  %r1 = tail call fastcc float @effect(ptr addrspace(1) %tx, ptr addrspace(2) %sm, <2 x float> %uv)
  %uv2 = fmul <2 x float> %uv, <float 0.5, float 0.5>
  %r2 = tail call fastcc float @effect(ptr addrspace(1) %tx, ptr addrspace(2) %sm, <2 x float> %uv2)
  %r3 = fadd float %r1, %r2
  %r = fadd float %r0, %r3''', COLOR_OUT + SAMPLE)),
    ('tex_two_textures', 'refuse', module_tex(TEX_OUT + '''
  %r1 = tail call fastcc float @effect(ptr addrspace(1) %tx, ptr addrspace(2) %sm, <2 x float> %uv)
  %r2 = tail call fastcc float @effect(ptr addrspace(1) %ty, ptr addrspace(2) %sm, <2 x float> %uv)
  %r3 = fadd float %r1, %r2
  %r = fadd float %r0, %r3''', COLOR_OUT + SAMPLE)),
    ('tex_mips', 'refuse', module_tex(TEX_OUT + '''
  %r1 = tail call fastcc float @mips(ptr addrspace(1) %tx)
  %r = fadd float %r0, %r1''', COLOR_OUT + '''define internal fastcc float @mips(ptr addrspace(1) %x) {
  %n = tail call i32 @air.get_num_mip_levels_texture_2d(ptr addrspace(1) %x)
  %f = uitofp i32 %n to float
  ret float %f
}
''')),
    ('tex_compare', 'refuse', module_tex(TEX_OUT + '''
  %r1 = tail call fastcc float @cmp(ptr addrspace(1) %tx, ptr addrspace(1) %ty)
  %r = fadd float %r0, %r1''', COLOR_OUT + '''define internal fastcc float @cmp(ptr addrspace(1) %x, ptr addrspace(1) %y) {
  %e = icmp eq ptr addrspace(1) %x, %y
  %f = select i1 %e, float 1.0, float 0.0
  ret float %f
}
''')),
]


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'cases.txt'), 'w') as cases:
        for name, expect, text in CASES:
            path = os.path.join(out, 'tables_%s.ll' % name)
            with open(path, 'w') as f:
                f.write(text)
            cases.write('%s\t%s\t0\t-\n' % (path, expect))


if __name__ == '__main__':
    main()
