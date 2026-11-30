#!/usr/bin/env python3
"""Round 21, part C1b of the kept-buffer port (nvk_air_to_nir.c air_k21_*): a helper past the translator's plan budget
that a call's constants fold to a straight line.

Writes AIR modules as LLVM text (no Apple compiler: they run on Linux too, run_chain.sh) and cases.txt, one line per
module: its file and what the port must say of it (chain: decided with such a helper, part 7; refuse: the translator
is asked; other: another part of the port decides; any: a random helper, whatever the port says of it must hold),
the conditional branches outside that helper (what the translator's module holds where the port says chain) and the
request's function constants ("-": none).
Each module is a fragment function whose device buffer is indexed through a phi, a loop's counter or an AIR
conversion's result (so the kept answer is asked and the port decides it from the function's CFG) and that calls the
helper `big` one or more times, itself or through another helper.

    gen_chain.py OUTDIR
"""
import os
import random
import re
import sys

HEAD = '''source_filename = "k21"
target datalayout = "e-p:64:64:64-i1:8:8-i8:8:8-i16:16:16-i32:32:32-i64:64:64-f32:32:32-f64:64:64-v16:16:16-v24:32:32-v32:32:32-v48:64:64-v64:64:64-v96:128:128-v128:128:128-v192:256:256-v256:256:256-v512:512:512-v1024:1024:1024-n8:16:32"
target triple = "air64-apple-macosx15.0.0"

%S = type { i32, float }
%R = type { %S, i32 }
'''
META = '''
attributes #0 = { convergent mustprogress nofree nounwind willreturn memory(read) "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="128" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }
attributes #1 = { convergent mustprogress nofree norecurse nosync nounwind willreturn memory(none) "approx-func-fp-math"="true" "frame-pointer"="all" "min-legal-vector-width"="0" "no-builtins" "no-infs-fp-math"="true" "no-nans-fp-math"="true" "no-signed-zeros-fp-math"="true" "no-trapping-math"="true" "stack-protector-buffer-size"="8" "unsafe-fp-math"="true" }

!llvm.module.flags = !{!0, !1, !2, !3, !4, !5, !6, !7, !8}
!llvm.ident = !{!9}
!air.version = !{!10}
!air.language_version = !{!11}
!air.compile_options = !{!12, !13, !14}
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
!9 = !{!"Apple metal version 32023.619 (metalfe-32023.619)"}
!10 = !{i32 2, i32 7, i32 0}
!11 = !{!"Metal", i32 3, i32 2, i32 0}
!12 = !{!"air.compile.denorms_disable"}
!13 = !{!"air.compile.fast_math_enable"}
!14 = !{!"air.compile.framebuffer_fetch_enable"}
!15 = !{ptr @fm, !16, !18}
!16 = !{!17}
!17 = !{!"air.render_target", i32 0, i32 0, !"air.arg_type_name", !"float4"}
!18 = !{!19, !20, !21, !22}
!19 = !{i32 0, !"air.position", !"air.center", !"air.no_perspective", !"air.arg_type_name", !"float4", !"air.arg_name", !"pos"}
!20 = !{i32 1, !"air.fragment_input", !"user(locn0)", !"air.center", !"air.perspective", !"air.arg_type_name", !"float2", !"air.arg_name", !"uv"}
!21 = !{i32 2, !"air.buffer", !"air.location_index", i32 0, i32 1, !"air.read", !"air.address_space", i32 1, !"air.arg_type_size", i32 4, !"air.arg_type_align_size", i32 4, !"air.arg_type_name", !"uint", !"air.arg_name", !"d"}
!22 = !{i32 3, !"air.buffer", !"air.location_index", i32 1, i32 1, !"air.read", !"air.address_space", i32 2, !"air.arg_type_size", i32 16, !"air.arg_type_align_size", i32 16, !"air.arg_type_name", !"float4", !"air.arg_name", !"w"}
'''


def number(nparams, body):
    """LLVM's numbering of unnamed values: the parameters, the first block, then each label and value in order.
    The body names them %v.NAME (a value) and %b.NAME (a block, its label line `b.NAME:`)."""
    ids, n = {}, nparams + 1
    for line in body.splitlines():
        m = re.match(r'^b\.(\w+):', line) or re.match(r'^\s+%v\.(\w+) = ', line)
        if m:
            key = ('b.' if line.startswith('b.') else 'v.') + m.group(1)
            assert key not in ids, key
            ids[key] = n
            n += 1
    out = re.sub(r'^b\.(\w+):', lambda m: '%d:' % ids['b.' + m.group(1)], body, flags=re.M)
    return re.sub(r'%([bv]\.\w+)', lambda m: '%%%d' % ids[m.group(1)] if m.group(1) in ids else m.group(0), out)


def entry(calls, in_arm=False):
    """The fragment function: the device buffer %2 indexed through a phi, `calls` (text that defines %v.r, a float) in
    the last block, or in one arm of the selection."""
    arm = calls if in_arm else ''
    tail = '' if in_arm else calls
    phi_r = '  %v.r = phi float [ %v.ra, %b.a ], [ 2.000000e+00, %b.c ]\n' if in_arm else ''
    body = '''  %v.d = load i32, ptr addrspace(1) %2, align 4
  %v.u = extractelement <2 x float> %1, i64 0
  %v.um = fmul fast float %v.u, 4.000000e+00
  %v.ui = fptosi float %v.um to i32
  %v.c = fcmp fast ogt float %v.u, 5.000000e-01
  br i1 %v.c, label %b.a, label %b.c
b.a:
  %v.ia = add nsw i32 %v.ui, 1
''' + arm.replace('%v.r =', '%v.ra =') + '''  br label %b.m
b.c:
  %v.ib = add nsw i32 %v.ui, 2
  br label %b.m
b.m:
  %v.i = phi i32 [ %v.ia, %b.a ], [ %v.ib, %b.c ]
''' + phi_r + '''  %v.i64 = zext i32 %v.i to i64
  %v.p = getelementptr inbounds i32, ptr addrspace(1) %2, i64 %v.i64
  %v.e = load i32, ptr addrspace(1) %v.p, align 4
  %v.ef = uitofp i32 %v.e to float
''' + tail + '''  %v.s = fadd fast float %v.r, %v.ef
  %v.o0 = insertelement <4 x float> undef, float %v.s, i64 0
  %v.o = shufflevector <4 x float> %v.o0, <4 x float> poison, <4 x i32> zeroinitializer
  ret <4 x float> %v.o
}
'''
    return ('define <4 x float> @fm(<4 x float> %0, <2 x float> %1, ptr addrspace(1) noundef readonly nocapture '
            '"air-buffer-no-alias" %2, ptr addrspace(2) noundef readonly nocapture "air-buffer-no-alias" %3) '
            'local_unnamed_addr #0 {\n' + number(4, body))


def big(ncases, params='i32 %0, float %1', sel='%0', pre='', case_extra=None, default_is_merge=True, post='',
        nparams=None, tail_switch=0):
    """The helper: a switch of `ncases` cases on `sel`, every case a block that scales %1 (float) and branches to the
    merge. pre: text before the switch (may end the first block and open others); case_extra: {case: text that ends
    the case's block itself}; default_is_merge: the default is the merge (the switches become ladders) or a block of
    its own; post: text in the merge after the phi (defines %v.out); tail_switch: a second switch of that many cases
    after the merge, its default a block of its own."""
    case_extra = case_extra or {}
    nparams = nparams if nparams is not None else len(re.findall(r'%\d+', params))
    b = pre
    b += '  switch i32 %s, label %s [\n' % (sel, '%b.merge' if default_is_merge else '%b.dflt')
    for k in range(ncases):
        b += '    i32 %d, label %%b.k%d\n' % (k, k)
    b += '  ]\n'
    phis = []
    for k in range(ncases):
        b += 'b.k%d:\n' % k
        if k in case_extra:
            text, src = case_extra[k]
            b += text
            phis += src
        else:
            b += '  %%v.m%d = fmul fast float %%1, %s\n  br label %%b.merge\n' % (k, '%d.000000e+00' % (k + 2))
            phis.append(('%%v.m%d' % k, '%%b.k%d' % k))
    if default_is_merge:
        phis.append(('%1', '%b.sw'))
    else:
        b += 'b.dflt:\n  %v.md = fadd fast float %1, 1.000000e+00\n  br label %b.merge\n'
        phis.append(('%v.md', '%b.dflt'))
    b += 'b.merge:\n  %v.phi = phi float ' + ', '.join('[ %s, %s ]' % p for p in phis) + '\n'
    b += post if post else '  %v.out = fadd fast float %v.phi, 0.000000e+00\n'
    if tail_switch:
        b += '  switch i32 %s, label %%b.t_d [\n' % sel
        for k in range(tail_switch):
            b += '    i32 %d, label %%b.t%d\n' % (k, k)
        b += '  ]\n'
        tp = []
        for k in range(tail_switch):
            b += 'b.t%d:\n  %%v.tm%d = fmul fast float %%v.out, %d.000000e+00\n  br label %%b.t_m\n' % (k, k, k + 3)
            tp.append('[ %%v.tm%d, %%b.t%d ]' % (k, k))
        b += 'b.t_d:\n  %v.tmd = fadd fast float %v.out, 5.000000e+00\n  br label %b.t_m\n'
        b += 'b.t_m:\n  %v.out2 = phi float ' + ', '.join(tp) + ', [ %v.tmd, %b.t_d ]\n  ret float %v.out2\n}\n'
    else:
        b += '  ret float %v.out\n}\n'
    # the switch's block where `pre` opened none (b.sw): the function's first
    body = number(nparams, b).replace('%b.sw', '%' + str(nparams))
    return 'define internal fastcc float @big(%s) unnamed_addr #1 {\n' % params + body


# two function constants (a uint, index 0, and a bool, index 1) as Apple's compiler declares them: the initializer's
# global, the constant's own global and the static initializer that copies one to the other (the form of
# translator/translator/tests/fixtures/gl/texture_env_three_sites_behind_a_switch.ll)
FCG = '''@_ZL4word = internal unnamed_addr addrspace(2) global i32 undef, align 4
@_Z4word.MTL_FC_INIT_0_j = internal unnamed_addr addrspace(2) externally_initialized constant i32 undef, section "air.fc_initializer", align 4
@_ZL4flag = internal unnamed_addr addrspace(2) global i8 undef, align 1
@_Z4flag.MTL_FC_INIT_1_b = internal unnamed_addr addrspace(2) externally_initialized constant i8 undef, section "air.fc_initializer", align 1
@llvm.global_ctors = appending global [1 x { i32, ptr, ptr }] [{ i32, ptr, ptr } { i32 65535, ptr @_GLOBAL__sub_I_k21.metal, ptr null }]

define internal void @_GLOBAL__sub_I_k21.metal() #2 section "air.static_init" {
  %1 = load i32, ptr addrspace(2) @_Z4word.MTL_FC_INIT_0_j, align 4
  store i32 %1, ptr addrspace(2) @_ZL4word, align 4
  %2 = load i8, ptr addrspace(2) @_Z4flag.MTL_FC_INIT_1_b, align 1, !range !32
  store i8 %2, ptr addrspace(2) @_ZL4flag, align 1
  ret void
}

'''
FCM = '''attributes #2 = { mustprogress nofree nosync nounwind willreturn }
!air.function_constants = !{!30, !31}
!30 = !{ptr addrspace(2) @_Z4word.MTL_FC_INIT_0_j, !"uint", !"word", i32 0, i1 true}
!31 = !{ptr addrspace(2) @_Z4flag.MTL_FC_INIT_1_b, !"bool", !"flag", i32 1, i1 true}
!32 = !{i8 0, i8 2}
'''


def module(entry_text, helper_text, fc=None):
    if fc is None:
        return HEAD + entry_text + helper_text + META
    return HEAD + FCG + entry_text + helper_text + META + FCM


CASES = []


def case(name, expect, entry_text, helper_text, own=1, fc=None):
    """`own`: the conditional branches outside the helper past the budget (the caller's, another helper's), which are
    all that the translator's module holds where the port says chain; `fc`: the module declares the two function
    constants and the request gives these ("index=bytes in hex,...", none where empty)"""
    CASES.append((name, expect, own, fc or '-', module(entry_text, helper_text, fc)))


def call(args, res='r'):
    return '  %%v.%s = tail call fastcc float @big(%s)\n' % (res, args)


def diamond(k, cond):
    """a case block that ends in a selection on `cond` (text defining %v.q<k>, an i1)"""
    text = cond + '''  br i1 %%v.q%d, label %%b.x%d, label %%b.y%d
b.x%d:
  %%v.xa%d = fmul fast float %%1, 7.000000e+00
  br label %%b.merge
b.y%d:
  %%v.ya%d = fadd fast float %%1, 7.000000e+00
  br label %%b.merge
''' % (k, k, k, k, k, k, k)
    return text, [('%%v.xa%d' % k, '%%b.x%d' % k), ('%%v.ya%d' % k, '%%b.y%d' % k)]


N = 60   # 62 source blocks, 179 with the ladder: past the 128 blocks of the plan's budget

# the selector a literal, a value read from memory, an expression of literals
case('lit', 'chain', entry(call('i32 5, float %v.ef')), big(N))
case('lit_default', 'chain', entry(call('i32 900, float %v.ef')), big(N))
case('lit_neg', 'chain', entry(call('i32 -3, float %v.ef')), big(N))
case('var', 'refuse', entry(call('i32 %v.d, float %v.ef')), big(N))
case('expr', 'chain', entry('  %v.x1 = lshr i32 325, 3\n  %v.x2 = and i32 %v.x1, 63\n' + call('i32 %v.x2, float %v.ef')), big(N))
case('expr_var', 'refuse', entry('  %v.x1 = lshr i32 %v.d, 3\n  %v.x2 = and i32 %v.x1, 63\n' + call('i32 %v.x2, float %v.ef')), big(N))
case('expr_arith', 'chain', entry('  %v.x1 = add i32 7, 9\n  %v.x2 = mul i32 %v.x1, 3\n  %v.x3 = sub i32 %v.x2, 40\n'
                                  '  %v.x4 = xor i32 %v.x3, 1\n  %v.x5 = or i32 %v.x4, 2\n' + call('i32 %v.x5, float %v.ef')), big(N))
# what the fold has no rule for: a shift left
case('expr_shl', 'refuse', entry('  %v.x1 = shl i32 3, 2\n' + call('i32 %v.x1, float %v.ef')), big(N))
# a structure's field (the splice elides the extract), a field of a structure in a structure, a field read from memory
ST = '  %v.s1 = insertvalue %S poison, i32 {sel}, 0\n  %v.s2 = insertvalue %S %v.s1, float %v.ef, 1\n'
case('struct', 'chain', entry(ST.format(sel='9') + call('%S %v.s2, float %v.ef')),
     big(N, params='%S %0, float %1', pre='  %v.f = extractvalue %S %0, 0\n', sel='%v.f'))
case('struct_var', 'refuse', entry(ST.format(sel='%v.d') + call('%S %v.s2, float %v.ef')),
     big(N, params='%S %0, float %1', pre='  %v.f = extractvalue %S %0, 0\n', sel='%v.f'))
case('struct_expr', 'chain', entry('  %v.x1 = lshr i32 325, 3\n  %v.x2 = and i32 %v.x1, 63\n' + ST.format(sel='%v.x2') +
                                   call('%S %v.s2, float %v.ef')),
     big(N, params='%S %0, float %1', pre='  %v.f = extractvalue %S %0, 0\n', sel='%v.f'))
NEST = ST + '  %v.r1 = insertvalue %R poison, %S %v.s2, 0\n  %v.r2 = insertvalue %R %v.r1, i32 3, 1\n'
case('nested', 'chain', entry(NEST.format(sel='11') + call('%R %v.r2, float %v.ef')),
     big(N, params='%R %0, float %1', pre='  %v.f = extractvalue %R %0, 0, 0\n', sel='%v.f'))
case('nested2', 'chain', entry(NEST.format(sel='11') + call('%R %v.r2, float %v.ef')),
     big(N, params='%R %0, float %1', pre='  %v.g = extractvalue %R %0, 0\n  %v.f = extractvalue %S %v.g, 0\n', sel='%v.f'))
case('nested_other', 'chain', entry(NEST.format(sel='%v.d') + call('%R %v.r2, float %v.ef')),
     big(N, params='%R %0, float %1', pre='  %v.f = extractvalue %R %0, 1\n', sel='%v.f'))
# a selection inside a case: on a value of the call (stays where the selector takes that case), on the selector
VARQ = '  %%v.q%d = fcmp fast ogt float %%1, 3.000000e+00\n'
case('inner_var_hit', 'refuse', entry(call('i32 5, float %v.ef')), big(N, case_extra={5: diamond(5, VARQ % 5)}))
case('inner_var_miss', 'chain', entry(call('i32 6, float %v.ef')), big(N, case_extra={5: diamond(5, VARQ % 5)}))
case('inner_const', 'chain', entry(call('i32 5, float %v.ef')),
     big(N, case_extra={5: diamond(5, '  %v.q5 = icmp ult i32 %0, 30\n')}))
case('inner_signed', 'chain', entry(call('i32 5, float %v.ef')),
     big(N, case_extra={5: diamond(5, '  %v.w5 = sub i32 %0, 9\n  %v.q5 = icmp slt i32 %v.w5, 0\n')}))
case('inner_zero_rule', 'chain', entry(call('i32 5, float %v.ef, i32 %v.d')),
     big(N, params='i32 %0, float %1, i32 %2', case_extra={5: diamond(5, '  %v.w5 = and i32 %0, 2\n  %v.q5 = icmp ult i32 %2, %v.w5\n')}))
case('inner_bools', 'chain', entry(call('i32 5, float %v.ef')),
     big(N, case_extra={5: diamond(5, '  %v.w5 = icmp eq i32 %0, 5\n  %v.z5 = icmp ugt i32 %0, 9\n  %v.o5 = or i1 %v.w5, %v.z5\n'
                                      '  %v.n5 = icmp ne i32 %0, 6\n  %v.q5 = and i1 %v.o5, %v.n5\n')}))
case('inner_ext', 'chain', entry(call('i32 5, float %v.ef')),
     big(N, case_extra={5: diamond(5, '  %v.w5 = icmp eq i32 %0, 5\n  %v.z5 = zext i1 %v.w5 to i32\n  %v.s5 = sext i1 %v.w5 to i32\n'
                                      '  %v.a5 = add i32 %v.z5, %v.s5\n  %v.q5 = icmp eq i32 %v.a5, 0\n')}))
case('inner_select', 'chain', entry(call('i32 5, float %v.ef, i32 %v.d')),
     big(N, params='i32 %0, float %1, i32 %2', case_extra={5: diamond(5, '  %v.w5 = icmp eq i32 %0, 5\n  %v.z5 = select i1 %v.w5, i32 4, i32 %2\n'
                                                                        '  %v.q5 = icmp eq i32 %v.z5, 4\n')}))
case('inner_select_var', 'refuse', entry(call('i32 5, float %v.ef, i32 %v.d')),
     big(N, params='i32 %0, float %1, i32 %2', case_extra={5: diamond(5, '  %v.w5 = icmp eq i32 %0, 6\n  %v.z5 = select i1 %v.w5, i32 4, i32 %2\n'
                                                                        '  %v.q5 = icmp eq i32 %v.z5, 4\n')}))
# forms the fold has no rule for, or that were not looked at: the port asks
case('inner_xor_bool', 'refuse', entry(call('i32 5, float %v.ef')),
     big(N, case_extra={5: diamond(5, '  %v.w5 = icmp eq i32 %0, 5\n  %v.q5 = xor i1 %v.w5, true\n')}))
case('inner_trunc', 'refuse', entry(call('i32 5, float %v.ef')),
     big(N, case_extra={5: diamond(5, '  %v.q5 = trunc i32 %0 to i1\n')}))
case('inner_bool_param', 'chain', entry(call('i32 5, float %v.ef, i1 true')),
     big(N, params='i32 %0, float %1, i1 %2', case_extra={5: diamond(5, '  %v.w5 = icmp eq i32 %0, 5\n  %v.q5 = and i1 %v.w5, %2\n')}))
# a branch before the switch on the selector (a phi of booleans decides a later one)
PRE = '''  %v.lo = icmp ult i32 %0, 30
  br i1 %v.lo, label %b.p1, label %b.p2
b.p1:
  br label %b.sw
b.p2:
  br label %b.sw
b.sw:
  %v.flag = phi i1 [ true, %b.p1 ], [ false, %b.p2 ]
  %v.n = phi i32 [ 1, %b.p1 ], [ %2, %b.p2 ]
'''
POST = '''  %v.t = icmp eq i32 %v.n, 1
  %v.both = and i1 %v.flag, %v.t
  br i1 %v.both, label %b.e1, label %b.e2
b.e1:
  %v.o1 = fmul fast float %v.phi, 2.000000e+00
  br label %b.end
b.e2:
  %v.o2 = fadd fast float %v.phi, 2.000000e+00
  br label %b.end
b.end:
  %v.out = phi float [ %v.o1, %b.e1 ], [ %v.o2, %b.e2 ]
'''
case('phi_lo', 'chain', entry(call('i32 5, float %v.ef, i32 %v.d')), big(N, params='i32 %0, float %1, i32 %2', pre=PRE, post=POST))
# the selector 40: the phi of the count is the call's value, the last branch stays: a diamond of its own, which keeps
# its inferred merge (round 21 on the Mac: decided, the translator's module holds that branch)
case('phi_hi', 'chain', entry(call('i32 40, float %v.ef, i32 %v.d')), big(N, params='i32 %0, float %1, i32 %2', pre=PRE, post=POST),
     own=2)
# selections left on a value the fold does not know (composite_color's last one: floating_point_color and the
# opacity): a triangle either way round, two in a row, a diamond; and shapes that are not a selection of their own
TRI = '''  %v.t = fcmp fast ogt float %v.phi, 1.000000e+00
  br i1 %v.t, label {a}, label {b}
b.e1:
  %v.o1 = fmul fast float %v.phi, 3.000000e+00
  br label %b.end
b.end:
  %v.out = phi float [ %v.o1, %b.e1 ], [ %v.phi, %b.merge ]
'''
case('left_triangle', 'chain', entry(call('i32 5, float %v.ef')), big(N, post=TRI.format(a='%b.e1', b='%b.end')), own=2)
case('left_triangle_false', 'chain', entry(call('i32 5, float %v.ef')), big(N, post=TRI.format(a='%b.end', b='%b.e1')),
     own=2)
TRI2 = TRI.format(a='%b.e1', b='%b.end').replace('%v.out =', '%v.out1 =') + '''  %v.t2 = fcmp fast olt float %v.out1, 5.000000e-01
  br i1 %v.t2, label %b.f1, label %b.f2
b.f1:
  %v.p1 = fadd fast float %v.out1, 1.000000e+00
  br label %b.end2
b.f2:
  %v.p2 = fmul fast float %v.out1, 5.000000e-01
  br label %b.end2
b.end2:
  %v.out = phi float [ %v.p1, %b.f1 ], [ %v.p2, %b.f2 ]
'''
case('left_two', 'chain', entry(call('i32 5, float %v.ef')), big(N, post=TRI2), own=3)
# a branch into a case block (no selection of its own) on a select of booleans: folded where the select's condition is
# a constant (forward_eval's OpSelect: the arm, here false), refused where the arm it picks is the buffer's
SELB = ('  %v.k = icmp eq i32 %0, {k}\n  %v.rt = fcmp fast ogt float %1, 2.000000e+00\n'
        '  %v.s = select i1 %v.k, i1 %v.rt, i1 false\n  br i1 %v.s, label %b.k3, label %b.sw\nb.sw:\n')
case('select_bool', 'chain', entry(call('i32 5, float %v.ef')), big(N, pre=SELB.format(k='999')))
case('select_bool_live', 'refuse', entry(call('i32 5, float %v.ef')), big(N, pre=SELB.format(k='5')))
# one target entered from another block left too: no selection of its own (its merge is not known here)
SHARED = '''  %v.t = fcmp fast ogt float %v.phi, 1.000000e+00
  br i1 %v.t, label %b.e1, label %b.e2
b.e2:
  %v.t2 = fcmp fast olt float %v.phi, 5.000000e-01
  br i1 %v.t2, label %b.e1, label %b.end
b.e1:
  %v.o1 = fmul fast float %v.phi, 3.000000e+00
  br label %b.end
b.end:
  %v.out = phi float [ %v.o1, %b.e1 ], [ %v.phi, %b.e2 ]
'''
case('left_shared', 'refuse', entry(call('i32 5, float %v.ef')), big(N, post=SHARED))
# a diamond in the case the constant picks, whose arms go to the switch's merge (entered by every case): refused
case('left_in_case', 'refuse', entry(call('i32 37, float %v.ef')),
     big(N, case_extra={37: diamond(37, '  %v.q37 = fcmp fast ogt float %1, 2.000000e+00\n')}))
# two calls; one of them with a value read from memory
case('two_calls', 'chain', entry(call('i32 5, float %v.ef', 'r0') + call('i32 44, float %v.r0')), big(N))
case('two_calls_var', 'refuse', entry(call('i32 5, float %v.ef', 'r0') + call('i32 %v.d, float %v.r0')), big(N))
# the call in an arm of the caller's selection
case('in_arm', 'chain', entry(call('i32 5, float 1.000000e+00'), in_arm=True), big(N))
# a default of its own: no switch's merge is its default, none is lowered, the OpSwitch stays (130 cases: past the
# budget unlowered)
case('own_default', 'refuse', entry(call('i32 5, float %v.ef')), big(130, default_is_merge=False))
# two switches: the first a ladder (so both are read by lower_switches), the second kept an OpSwitch
case('two_switches', 'refuse', entry(call('i32 5, float %v.ef')), big(N, tail_switch=4))
# within the budget: the planner's (8 cases: the port's part 6; 20 cases: more than the port reads)
case('small8', 'other', entry(call('i32 5, float %v.ef')), big(8))
case('small20', 'refuse', entry(call('i32 5, float %v.ef')), big(20))
# not plain values: a pointer parameter, memory
case('pointer', 'refuse', entry(call('i32 5, float %v.ef, ptr addrspace(2) %3')),
     big(N, params='i32 %0, float %1, ptr addrspace(2) nocapture readonly %2', nparams=3,
         post='  %v.ld = load float, ptr addrspace(2) %2, align 4\n  %v.out = fadd fast float %v.phi, %v.ld\n'))


# ---- other callers: a one-block entry, a helper with branches between the entry and the helper, a loop's body

def entry_flat(calls):
    """A one-block fragment function: the buffer indexed with an AIR conversion's result (asked; no phi anywhere)."""
    body = '''  %v.d = load i32, ptr addrspace(1) %2, align 4
  %v.u = extractelement <2 x float> %1, i64 0
  %v.um = fmul fast float %v.u, 4.000000e+00
  %v.i = tail call i32 @air.convert.u.i32.f.f32(float %v.um)
  %v.i64 = zext i32 %v.i to i64
  %v.p = getelementptr inbounds i32, ptr addrspace(1) %2, i64 %v.i64
  %v.e = load i32, ptr addrspace(1) %v.p, align 4
  %v.ef = uitofp i32 %v.e to float
''' + calls + '''  %v.s = fadd fast float %v.r, %v.ef
  %v.o0 = insertelement <4 x float> undef, float %v.s, i64 0
  %v.o = shufflevector <4 x float> %v.o0, <4 x float> poison, <4 x i32> zeroinitializer
  ret <4 x float> %v.o
}
declare i32 @air.convert.u.i32.f.f32(float) local_unnamed_addr #1
'''
    return ('define <4 x float> @fm(<4 x float> %0, <2 x float> %1, ptr addrspace(1) noundef readonly nocapture '
            '"air-buffer-no-alias" %2, ptr addrspace(2) noundef readonly nocapture "air-buffer-no-alias" %3) '
            'local_unnamed_addr #0 {\n' + number(4, body))


def entry_loop(calls):
    """A fragment function with a do-while loop of three blocks, the buffer indexed with its counter; `calls` in the
    block between the header and the latch (%v.w: a float of this iteration; defines %v.r)."""
    body = '''  %v.d = load i32, ptr addrspace(1) %2, align 4
  br label %b.h
b.h:
  %v.i = phi i32 [ 0, %4 ], [ %v.i1, %b.l ]
  %v.acc = phi float [ 0.000000e+00, %4 ], [ %v.a1, %b.l ]
  %v.i64 = zext i32 %v.i to i64
  %v.p = getelementptr inbounds i32, ptr addrspace(1) %2, i64 %v.i64
  %v.e = load i32, ptr addrspace(1) %v.p, align 4
  %v.w = uitofp i32 %v.e to float
  br label %b.b
b.b:
''' + calls + '''  br label %b.l
b.l:
  %v.a1 = fadd fast float %v.acc, %v.r
  %v.i1 = add nuw nsw i32 %v.i, 1
  %v.x = icmp eq i32 %v.i1, 4
  br i1 %v.x, label %b.out, label %b.h
b.out:
  %v.o0 = insertelement <4 x float> undef, float %v.a1, i64 0
  %v.o = shufflevector <4 x float> %v.o0, <4 x float> poison, <4 x i32> zeroinitializer
  ret <4 x float> %v.o
}
'''
    return ('define <4 x float> @fm(<4 x float> %0, <2 x float> %1, ptr addrspace(1) noundef readonly nocapture '
            '"air-buffer-no-alias" %2, ptr addrspace(2) noundef readonly nocapture "air-buffer-no-alias" %3) '
            'local_unnamed_addr #0 {\n' + number(4, body))


def mid(sel, ty='i32', pre='', arg=None):
    """A helper with a selection that calls the helper `big` in its last block (float %0, `ty` %1); `arg`: big's first
    argument (`ty` sel by default), `pre`: text at the start of the last block."""
    body = '''  %v.c = fcmp fast ogt float %0, 2.000000e+00
  br i1 %v.c, label %b.a, label %b.m
b.a:
  %v.h = fmul fast float %0, 5.000000e-01
  br label %b.m
b.m:
  %v.x = phi float [ %v.h, %b.a ], [ %0, %2 ]
''' + pre + '''  %v.r = tail call fastcc float @big(''' + (arg or ty + ' ' + sel) + ''', float %v.x)
  ret float %v.r
}
'''
    return 'define internal fastcc float @mid(float %0, ' + ty + ' %1) unnamed_addr #1 {\n' + number(2, body)


case('flat', 'chain', entry_flat(call('i32 5, float %v.ef')), big(N), own=0)
case('flat_var', 'refuse', entry_flat(call('i32 %v.d, float %v.ef')), big(N))
case('flat_phi', 'chain', entry_flat(call('i32 5, float %v.ef, i32 %v.d')), big(N, params='i32 %0, float %1, i32 %2', pre=PRE, post=POST), own=0)
case('loop_body', 'chain', entry_loop(call('i32 5, float %v.w')), big(N))
case('loop_body_var', 'refuse', entry_loop(call('i32 %v.d, float %v.w')), big(N))
MIDCALL = '  %v.r = tail call fastcc float @mid(float %v.ef, i32 5)\n'
case('via_helper', 'chain', entry(MIDCALL), mid('7') + big(N), own=2)
# the selector the middle helper's own parameter: a literal once both are spliced (the middle one first: the entry's
# calls are spliced, then the calls its body brought), read through the middle helper's call (round 21, on the Mac)
case('via_helper_param', 'chain', entry(MIDCALL), mid('%1') + big(N), own=2)
case('via_helper_param_var', 'refuse', entry('  %v.r = tail call fastcc float @mid(float %v.ef, i32 %v.d)\n'),
     mid('%1') + big(N))
# the middle helper called twice: each of its calls a splice of its own, each must fold
MID2 = ('  %v.r1 = tail call fastcc float @mid(float %v.ef, i32 5)\n'
        '  %v.r2 = tail call fastcc float @mid(float %v.r1, i32 {two})\n  %v.r = fadd fast float %v.r1, %v.r2\n')
case('via_helper_param_twice', 'chain', entry(MID2.format(two='900')), mid('%1') + big(N), own=3)
case('via_helper_param_twice_var', 'refuse', entry(MID2.format(two='%v.d')), mid('%1') + big(N))
# a structure passed on unchanged (composite_color's ShaderState, from composite): the extract in the helper past the
# budget elided through the middle helper's parameter to the entry's insertvalue
MIDS = '  %v.r = tail call fastcc float @mid(float %v.ef, %S %v.s2)\n'
BIGS = dict(params='%S %0, float %1', pre='  %v.f = extractvalue %S %0, 0\n', sel='%v.f')
case('via_helper_struct', 'chain', entry(ST.format(sel='9') + MIDS), mid('%1', ty='%S') + big(N, **BIGS), own=2)
case('via_helper_struct_var', 'refuse', entry(ST.format(sel='%v.d') + MIDS), mid('%1', ty='%S') + big(N, **BIGS))
# the middle helper extracts the field itself (its splice elides that extract) and passes the integer on
case('via_helper_struct_field', 'chain', entry(ST.format(sel='9') + MIDS),
     mid('%1', ty='%S', pre='  %v.g = extractvalue %S %1, 0\n', arg='i32 %v.g') + big(N), own=2)
# the middle helper rebuilds the structure from its parameter's field: an insert chain through a spliced parameter
case('via_helper_struct_rebuilt', 'chain', entry(ST.format(sel='9') + MIDS),
     mid('%1', ty='%S', pre='  %v.t1 = insertvalue %S %1, float %0, 1\n', arg='%S %v.t1') + big(N, **BIGS), own=2)


# ---- function constants: the selector out of the request's constants, read through the folding view (air_k18_*)

W = '  %v.w = load i32, ptr addrspace(2) @_ZL4word, align 4\n'
WSEL = W + '  %v.x1 = lshr i32 %v.w, 25\n  %v.x2 = and i32 %v.x1, 63\n'
FB = ('  %v.fb8 = load i8, ptr addrspace(2) @_ZL4flag, align 1, !range !32\n'
      '  %v.fb = icmp ne i8 %v.fb8, 0\n')
case('fc_word', 'chain', entry(WSEL + call('i32 %v.x2, float %v.ef')), big(N), fc='0=0500004a,1=01')
case('fc_word_low', 'chain', entry(WSEL + call('i32 %v.x2, float %v.ef')), big(N), fc='0=05000002,1=00')
case('fc_direct', 'chain', entry(W + call('i32 %v.w, float %v.ef')), big(N), fc='0=07000000,1=01')
case('fc_direct_default', 'chain', entry(W + call('i32 %v.w, float %v.ef')), big(N), fc='0=ffffffff,1=01')
# a structure's field, the selector of the constants (the shape the round's real function is expected to have)
case('fc_struct', 'chain', entry(WSEL + ST.format(sel='%v.x2') + call('%S %v.s2, float %v.ef')),
     big(N, params='%S %0, float %1', pre='  %v.f = extractvalue %S %0, 0\n', sel='%v.f'), fc='0=0500004a,1=01')
# the bool constant a parameter that a selection inside the chosen case reads
for flag in ('01', '00'):
    case('fc_bool_param_' + flag, 'chain', entry(WSEL + FB + call('i32 %v.x2, float %v.ef, i1 %v.fb')),
         big(N, params='i32 %0, float %1, i1 %2',
             case_extra={37: diamond(37, '  %v.w37 = icmp eq i32 %0, 37\n  %v.q37 = and i1 %v.w37, %2\n')}),
         fc='0=0500004a,1=' + flag)
# two calls in the arms of a selection on the bool constant, one with a selector read from memory: the constants keep
# one arm
ARMS = WSEL + FB + '''  br i1 %v.fb, label %b.fl, label %b.fd
b.fl:
  %v.rl = tail call fastcc float @big(i32 %v.x2, float %v.ef)
  br label %b.fj
b.fd:
  %v.rd = tail call fastcc float @big(i32 %v.d, float %v.ef)
  br label %b.fj
b.fj:
  %v.r = phi float [ %v.rl, %b.fl ], [ %v.rd, %b.fd ]
'''
case('fc_arm_kept', 'chain', entry(ARMS), big(N), fc='0=0500004a,1=01')
case('fc_arm_var', 'refuse', entry(ARMS), big(N), fc='0=0500004a,1=00')
# the helper reads the constants itself: loads the function-constant folding substitutes, in the selector, in a
# selection inside the chosen case, and as the selector (the folding then leaves the helper a straight line itself)
HW = '  %v.hw = load i32, ptr addrspace(2) @_ZL4word, align 4\n'
HB = '  %v.hb8 = load i8, ptr addrspace(2) @_ZL4flag, align 1, !range !32\n  %v.hb = icmp ne i8 %v.hb8, 0\n'
case('fc_in_helper', 'chain', entry(call('i32 5, float %v.ef')),
     big(N, pre=HW + '  %v.hx = lshr i32 %v.hw, 25\n', sel='%v.hx'), fc='0=0500004a,1=01')
for flag in ('01', '00'):
    case('fc_in_helper_bool_' + flag, 'chain', entry(call('i32 5, float %v.ef')),
         big(N, case_extra={5: diamond(5, HB + '  %v.w5 = icmp eq i32 %0, 5\n  %v.q5 = and i1 %v.w5, %v.hb\n')}),
         fc='0=0500004a,1=' + flag)
    case('fc_in_helper_branch_' + flag, 'chain', entry(call('i32 5, float %v.ef')),
         big(N, case_extra={5: diamond(5, HB.replace('%v.hb =', '%v.q5 ='))}), fc='0=0500004a,1=' + flag)
case('fc_in_helper_switch', 'other', entry(call('i32 5, float %v.ef')), big(N, pre=HW, sel='%v.hw'), fc='0=07000000,1=01')
# a value read from memory in the helper that no constant decides
case('fc_in_helper_mem', 'refuse', entry(call('i32 5, float %v.ef')),
     big(N, pre=HW + '  %v.hx = lshr i32 %v.hw, 25\n', sel='%v.hx',
         case_extra={5: diamond(5, '  %v.m5 = load i32, ptr addrspace(2) @_Z4word.MTL_FC_INIT_0_j, align 4\n'
                                   '  %v.q5 = icmp eq i32 %v.m5, 3\n')}), fc='0=0500004a,1=01')
# the initializer's global read in the function itself (not how Apple's compiler reads a constant): no folding view
case('fc_raw', 'refuse', entry('  %v.w = load i32, ptr addrspace(2) @_Z4word.MTL_FC_INIT_0_j, align 4\n' +
                               call('i32 %v.w, float %v.ef')), big(N), fc='0=07000000,1=01')


def rand_big(seed):
    """A random helper of forward branches only: blocks that end in a branch, in a selection on a value the call's
    literal decides (most of them) or on the call's data, or in a switch whose cases join at its default (a ladder);
    every block adds to a float it takes from its predecessors. (i32 %0: the literal, float %1, i32 %2: data.)
    Whatever the port says of it must hold. With `wild`, switches of any targets too (the translator keeps most of
    those an OpSwitch, and its construction then takes the function)."""
    r = random.Random(seed)
    wild = seed % 8 == 7
    n = r.choice([90, 135, 150, 200])
    succs = [[] for _ in range(n)]
    for j in range(1, n):
        c = [p for p in range(max(0, j - r.choice([1, 1, 2, 4, 12])), j) if wild or len(succs[p]) < 2]
        succs[r.choice(c) if c else j - 1].append(j)
    for i in range(n - 1):
        if not succs[i]:
            succs[i].append(r.randrange(i + 1, min(n, i + 9)))
        elif len(succs[i]) == 1 and r.random() < 0.5:
            c = [j for j in range(i + 1, min(n, i + 10)) if j not in succs[i]]
            if c:
                succs[i].append(r.choice(c))
    # a switch whose cases are blocks of their own that join at its default, where a block had one successor
    gadget = {i: r.sample(range(16), r.randrange(2, 7)) for i in range(n - 1) if len(succs[i]) == 1 and r.random() < 0.12}
    incoming = [['[ %%v.f%d, %%b.n%d ]' % (p, p) for p in range(n) if j in succs[p]] for j in range(n)]
    ints = [['[ %d, %%b.n%d ]' % (r.choice([1, 1, 2]), p) for p in range(n) if j in succs[p]] for j in range(n)]
    for i, vals in gadget.items():
        for k in range(len(vals)):
            incoming[succs[i][0]].append('[ %%v.g%d_%d, %%b.g%d_%d ]' % (i, k, i, k))
            ints[succs[i][0]].append('[ %d, %%b.g%d_%d ]' % (r.choice([1, 1, 2]), i, k))
    var = 0.03
    b = ''
    for i in range(n):
        if i:
            b += 'b.n%d:\n' % i
        has_int = False
        if len(incoming[i]) >= 2:
            b += '  %%v.in%d = phi float %s\n' % (i, ', '.join(incoming[i]))
            has_int = r.random() < 0.3
            if has_int:
                b += '  %%v.pi%d = phi i32 %s\n' % (i, ', '.join(ints[i]))
            src = '%%v.in%d' % i
        else:
            src = incoming[i][0].split()[1].rstrip(',') if i else '%1'
        b += '  %%v.f%d = fadd fast float %s, %d.000000e+00\n' % (i, src, r.randrange(1, 9))
        out = succs[i]

        def selector():
            nonlocal b
            if r.random() < var:
                return '%2'
            if r.random() < 0.5:
                b += '  %%v.sa%d = and i32 %%0, 7\n' % i
                return '%%v.sa%d' % i
            return '%0'
        if not out:
            b += '  ret float %%v.f%d\n}\n' % i
        elif i in gadget:
            sel = selector()
            b += '  switch i32 %s, label %%b.n%d [\n' % (sel, out[0])
            for k, v in enumerate(gadget[i]):
                b += '    i32 %d, label %%b.g%d_%d\n' % (v, i, k)
            b += '  ]\n'
            for k in range(len(gadget[i])):
                b += 'b.g%d_%d:\n  %%v.g%d_%d = fmul fast float %%v.f%d, %d.000000e+00\n  br label %%b.n%d\n' % (i, k, i, k, i, k + 2, out[0])
        elif len(out) == 1:
            b += '  br label %%b.n%d\n' % out[0]
        elif len(out) == 2:
            kind = r.randrange(6) if r.random() >= var else 6 + r.randrange(3)
            if kind == 4 and not has_int:
                kind = 0
            b += ['  %%v.c%d = icmp ult i32 %%0, %d\n' % (i, r.randrange(1, 16)),
                  '  %%v.a%d = and i32 %%0, %d\n  %%v.c%d = icmp eq i32 %%v.a%d, %d\n' % (i, r.choice([1, 3, 5]), i, i, r.randrange(2)),
                  '  %%v.a%d = sub i32 %%0, %d\n  %%v.c%d = icmp slt i32 %%v.a%d, 0\n' % (i, r.randrange(1, 16), i, i),
                  '  %%v.a%d = lshr i32 %%0, %d\n  %%v.c%d = icmp ne i32 %%v.a%d, %d\n' % (i, r.randrange(1, 3), i, i, r.randrange(3)),
                  '  %%v.c%d = icmp eq i32 %%v.pi%d, 1\n' % (i, i),
                  '  %%v.a%d = icmp ugt i32 %%0, %d\n  %%v.z%d = icmp ult i32 %%0, %d\n  %%v.c%d = %s i1 %%v.a%d, %%v.z%d\n' % (
                      i, r.randrange(16), i, r.randrange(16), i, r.choice(['or', 'and']), i, i),
                  '  %%v.c%d = icmp ugt i32 %%2, %d\n' % (i, r.randrange(1, 16)),
                  '  %%v.c%d = fcmp fast ogt float %%v.f%d, %d.000000e+00\n' % (i, i, r.randrange(1, 40)),
                  '  %%v.a%d = icmp ugt i32 %%0, %d\n  %%v.z%d = icmp ugt i32 %%2, 7\n  %%v.c%d = or i1 %%v.a%d, %%v.z%d\n' % (
                      i, r.randrange(16), i, i, i, i)][kind]
            a, c = (out[0], out[1]) if r.random() < 0.5 else (out[1], out[0])
            b += '  br i1 %%v.c%d, label %%b.n%d, label %%b.n%d\n' % (i, a, c)
        else:
            sel = selector()
            dflt = max(out) if r.random() < 0.8 else out[0]
            vals = r.sample(range(16), len(out) - 1)
            b += '  switch i32 %s, label %%b.n%d [\n' % (sel, dflt)
            for v, t in zip(vals, [t for t in out if t != dflt]):
                b += '    i32 %d, label %%b.n%d\n' % (v, t)
            b += '  ]\n'
    return ('define internal fastcc float @big(i32 %0, float %1, i32 %2) unnamed_addr #1 {\n' +
            number(3, b).replace('%b.n0', '%3'), r.randrange(16))


# Round 22 (piece 1): a switch whose default is a block of `unreachable` alone, as Apple's compiler writes one whose cases
# cover every value of the selector (RenderBox's Gradient::fold_value, value, color, primitive_shape). The helper is
# planned (part 6: selection_merges cuts the switch's edge to it, infer_switch_merges reads the live targets only, the
# emitter keeps the default as an OpUnreachable); the port decides the buffer (other) where post_idom without the cut
# gives every other block the same post-dominator, and refuses the rest.


def dead(pre='', cases=3, case_extra=None, dead_text='  unreachable\n', extra_targets='', post='', between=''):
    """a helper (i32 %0, float %1) whose switch on %0 has `cases` cases and the default b.dead; pre opens the function
    (the switch's block b.sw where pre opens none); between: blocks written between the cases and b.dead"""
    case_extra = case_extra or {}
    b = pre + '  switch i32 %0, label %b.dead [\n'
    for k in range(cases):
        b += '    i32 %d, label %%b.k%d\n' % (k, k)
    b += extra_targets + '  ]\n'
    phis = []
    for k in range(cases):
        b += 'b.k%d:\n' % k
        if k in case_extra:
            text, src = case_extra[k]
            b += text
            phis += src
        else:
            b += '  %%v.m%d = fmul fast float %%1, %d.000000e+00\n  br label %%b.merge\n' % (k, k + 2)
            phis.append(('%%v.m%d' % k, '%%b.k%d' % k))
    b += between + 'b.dead:\n' + dead_text
    b += 'b.merge:\n  %v.phi = phi float ' + ', '.join('[ %s, %s ]' % q for q in phis) + '\n'
    b += post + '  ret float %v.phi\n}\n'
    return 'define internal fastcc float @big(i32 %0, float %1) unnamed_addr #1 {\n' + \
        number(2, b).replace('%b.sw', '%2')


DCALL = entry(call('i32 %v.d, float %v.ef'))
case('dead_default', 'other', DCALL, dead())
case('dead_one_case', 'other', DCALL, dead(cases=1))
case('dead_inner', 'other', DCALL, dead(case_extra={1: diamond(1, VARQ % 1)}))
case('dead_after_selection', 'other', DCALL,
     dead(pre='  %v.c0 = icmp ugt i32 %0, 7\n  br i1 %v.c0, label %b.pa, label %b.pb\nb.pa:\n  br label %b.j\n'
              'b.pb:\n  br label %b.j\nb.j:\n'))
# refused: a block reaching the switch and, around it, its merge (post_idom without the cut gives it none)
case('dead_around', 'refuse', DCALL,
     dead(pre='  %v.c0 = icmp ugt i32 %0, 7\n  br i1 %v.c0, label %b.s, label %b.merge\nb.s:\n',
          case_extra={0: ('  %v.m0 = fmul fast float %1, 2.000000e+00\n  br label %b.merge\n',
                          [('%v.m0', '%b.k0'), ('%1', '%2')])}))
case('dead_insts', 'refuse', DCALL, dead(dead_text='  %v.z = fadd fast float %1, 1.000000e+00\n  unreachable\n'))
case('dead_as_case', 'refuse', DCALL, dead(extra_targets='    i32 9, label %b.dead\n'))
case('dead_by_branch', 'refuse', DCALL,
     dead(case_extra={1: ('  %v.q1 = fcmp fast ogt float %1, 3.000000e+00\n  br i1 %v.q1, label %b.dead, label %b.x1\n'
                          'b.x1:\n  %v.m1 = fmul fast float %1, 3.000000e+00\n  br label %b.merge\n',
                          [('%v.m1', '%b.x1')])}))
case('dead_after_loop', 'refuse', DCALL,
     dead(pre='  br label %b.l\nb.l:\n  %v.li = phi i32 [ 0, %2 ], [ %v.ln, %b.l ]\n  %v.ln = add i32 %v.li, 1\n'
              '  %v.lc = icmp ult i32 %v.ln, %0\n  br i1 %v.lc, label %b.l, label %b.s\nb.s:\n'))


# Round 22 (piece 1, RenderBox's Gradient::value): a switch whose cases leave through a block they share (j) on the way to
# the switch's merge, one case's selection branching to j or past it to the merge: privatize_switch_case_continuations
# clones j for each case but the last before the plan (structured_plan's privatize_shared_continuations_for_ladder), the
# selection's merge then the switch's (a merge nested selections share, synthesized); the port does the same.


def helper(body):
    return 'define internal fastcc float @big(i32 %0, float %1) unnamed_addr #1 {\n' + number(2, body)


def bypass(dflt='dead', loop_in_j=False, ncases=3):
    b = '  switch i32 %0, label %b.d [\n'
    for k in range(ncases):
        b += '    i32 %d, label %%b.k%d\n' % (k, k)
    b += '  ]\n'
    srcs = []
    for k in range(ncases - 1):
        b += 'b.k%d:\n  %%v.a%d = fmul fast float %%1, %d.000000e+00\n  br label %%b.j\n' % (k, k, k + 2)
        srcs.append('[ %%v.a%d, %%b.k%d ]' % (k, k))
    k = ncases - 1
    b += ('b.k%d:\n  %%v.q = fcmp fast ogt float %%1, 3.000000e+00\n  %%v.a%d = fadd fast float %%1, 5.000000e+00\n'
          '  br i1 %%v.q, label %%b.j, label %%b.m\n' % (k, k))
    srcs.append('[ %%v.a%d, %%b.k%d ]' % (k, k))
    if dflt == 'dead':
        b += 'b.d:\n  unreachable\n'
    else:
        b += 'b.d:\n  %v.ad = fadd fast float %1, 1.000000e+00\n  br label %b.j\n'
        srcs.append('[ %v.ad, %b.d ]')
    b += 'b.j:\n  %v.pj = phi float ' + ', '.join(srcs) + '\n'
    if loop_in_j:
        b += '  br label %b.l\nb.l:\n  %v.li = phi i32 [ 0, %b.j ], [ %v.ln, %b.l ]\n  %v.ln = add i32 %v.li, 1\n' \
             '  %v.lc = icmp ult i32 %v.ln, %0\n  br i1 %v.lc, label %b.l, label %b.m\n'
        pred = '%b.l'
    else:
        b += '  br label %b.m\n'
        pred = '%b.j'
    b += 'b.m:\n  %%v.pm = phi float [ %%v.pj, %s ], [ 0.000000e+00, %%b.k%d ]\n  ret float %%v.pm\n}\n' % (pred, k)
    return helper(b)


case('case_bypass_dead', 'other', DCALL, bypass())
case('case_bypass_default', 'other', DCALL, bypass(dflt='block'))
case('case_bypass_two', 'other', DCALL, bypass(ncases=2))
case('case_bypass_loop', 'refuse', DCALL, bypass(loop_in_j=True))
# the translator's own unit case (clone_crossarm privatize_switch_case_continuations_clones_shared_case_tails): tails
# shared across cases, the default the merge (the switches lowered: whatever the port says must hold)
case('case_tails', 'any', DCALL, helper('''  switch i32 %0, label %b.m [
    i32 4, label %b.four
    i32 3, label %b.three
    i32 2, label %b.two
    i32 1, label %b.one
  ]
b.one:
  %v.a1 = fmul fast float %1, 2.000000e+00
  br label %b.t2
b.two:
  %v.a2 = fmul fast float %1, 3.000000e+00
  br label %b.t1
b.three:
  %v.a3 = fmul fast float %1, 4.000000e+00
  br label %b.t1
b.four:
  %v.a4 = fmul fast float %1, 5.000000e+00
  br label %b.m
b.t1:
  %v.p1 = phi float [ %v.a2, %b.two ], [ %v.a3, %b.three ]
  br label %b.t2
b.t2:
  %v.p2 = phi float [ %v.a1, %b.one ], [ %v.p1, %b.t1 ]
  br label %b.m
b.m:
  %v.pm = phi float [ %v.p2, %b.t2 ], [ %v.a4, %b.four ], [ %1, %2 ]
  ret float %v.pm
}
'''))
# the same with a dead default (the switches kept: the case tails cloned)
case('case_tails_dead', 'other', DCALL, helper('''  switch i32 %0, label %b.d [
    i32 4, label %b.four
    i32 3, label %b.three
    i32 2, label %b.two
    i32 1, label %b.one
  ]
b.one:
  %v.a1 = fmul fast float %1, 2.000000e+00
  br label %b.t2
b.two:
  %v.a2 = fmul fast float %1, 3.000000e+00
  br label %b.t1
b.three:
  %v.a3 = fmul fast float %1, 4.000000e+00
  br label %b.t1
b.four:
  %v.a4 = fmul fast float %1, 5.000000e+00
  br label %b.m
b.d:
  unreachable
b.t1:
  %v.p1 = phi float [ %v.a2, %b.two ], [ %v.a3, %b.three ]
  br label %b.t2
b.t2:
  %v.p2 = phi float [ %v.a1, %b.one ], [ %v.p1, %b.t1 ]
  br label %b.m
b.m:
  %v.pm = phi float [ %v.p2, %b.t2 ], [ %v.a4, %b.four ]
  ret float %v.pm
}
'''))


for seed in range(96):
    helper, lit = rand_big(seed)
    case('rand%02d' % seed, 'any', entry(call('i32 %d, float %%v.ef, i32 %%v.d' % lit)), helper)


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, 'cases.txt'), 'w') as cases:
        for name, expect, own, fc, text in CASES:
            path = os.path.join(out, 'chain_%s.ll' % name)
            with open(path, 'w') as f:
                f.write(text)
            cases.write('%s\t%s\t%d\t%s\n' % (path, expect, own, fc))


if __name__ == '__main__':
    main()
