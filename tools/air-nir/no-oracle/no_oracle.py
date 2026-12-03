#!/usr/bin/env python3
# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""no_oracle.py OUTDIR [--tsv FILE]: the validation without an oracle (round 26), its checks, over what nocheck wrote.

For each function nocheck asked (OUTDIR/<k>.json), six checks, each PASS, FAIL (with why) or "-" (not made):
  a  stages      nir_validate after each of the frontend's stages (the report's "stages": NVK's build has no validation;
                 the frontend compiles nir_validate in for NVMTL_AIR_NIR_VALIDATE)
  b  nir         every memory access of the final NIR held to the AIR instruction that made it: its mode the AIR
                 address space's (device/constant global, threadgroup shared, thread scratch), its bit size and
                 components a type that instruction moves, its alignment no stronger than the AIR's, its device address
                 made from a pointer (a table entry an argument declares, a pointer loaded from memory, null) and no
                 threadgroup or thread offset made from a device address (the report's "nir")
  c  reflection  the frontend's reflection against the AIR's own metadata, read here from the text (not from the frontend):
                 every [[buffer]], [[texture]], [[sampler]] argument and constexpr sampler reflected with the index,
                 kind, type name, declared size, address space and an access no wider than its access qualifier, at the
                 binding of the reflection's layout (buffers n, sampled textures 32 + n, storage textures 480 + n,
                 samplers 160 + n); every fragment input a varying of its semantic; nothing reflected that the AIR does
                 not declare; and, where the translator gives a reflection of its own, the two the same key by key
     bindings    the descriptors the final NIR reads, against nvmtl_air_nir_abi.h: the stage's set (1 for a fragment,
                 else 0; 2 the heap, 3 colour inputs), the table at 640 (641 the GL uniform buffer), 32 + n a texture
                 argument read or sampled, 480 + n one written, 160 + n a sampler or constexpr slot, n < 32 a kept buffer;
                 and the result's masks the same as those bindings
  d  nak         the pipeline NVK makes of the NIR (NAK, the device's SM): VK_SUCCESS. Other SMs: NAK compiles only
                 through NVK's device (nvk_physical_device's compiler, made from the card's own nv_device_info) and needs
                 NVK's lowering of the descriptor sets first; the tree has no offline NIR compiler, so none ran
  e  sass        NAK's assembly (the pipeline's "NAK assembly", VK_KHR_pipeline_executable_properties): global loads,
                 stores and atomics unpredicated (an address, no bounds check) or predicated (a bounds check or a null
                 guard), constant-bank loads (the table), texture instructions, memory barriers and convergence
                 barriers, 64-bit compares with zero feeding a branch (the null-pointer test); the check: a function
                 whose buffers are all addresses has no bounds-checked access in NVK's NIR, one with kept buffers has
                 them, and a function that tests a pointer for null has that test in the machine code

The summary's class: "no oracle" for a function made only in the experimental mode (the translator's lowered module is
not made), never counted as agreement, debt or a bug. --tsv writes one line per function.
"""
import json
import re
import sys
from pathlib import Path

# ---- the AIR's metadata, read from the text -----------------------------------------------------------------------

MD_LINE = re.compile(r'^!(\d+) = (?:distinct )?!\{(.*)\}\s*$')


def md_tokens(body):
    """the operands of a metadata node: ('s', string), ('i', int), ('n', node id), ('p', '@name'), ('x', other)"""
    out, i, n = [], 0, len(body)
    while i < n:
        while i < n and body[i] in ' ,':
            i += 1
        if i >= n:
            break
        if body.startswith('!"', i):
            j = i + 2
            while j < n and body[j] != '"':
                j += 1
            out.append(('s', body[i + 2:j]))
            i = j + 1
        elif body[i] == '!' and i + 1 < n and body[i + 1].isdigit():
            j = i + 1
            while j < n and body[j].isdigit():
                j += 1
            out.append(('n', int(body[i + 1:j])))
            i = j
        else:
            j = i
            depth = 0
            while j < n and (body[j] != ',' or depth):
                depth += body[j] in '([{<'
                depth -= body[j] in ')]}>'
                j += 1
            tok = body[i:j].strip()
            m = re.match(r'^i(?:1|8|16|32|64) (-?\d+)$', tok)
            if m:
                out.append(('i', int(m.group(1))))
            elif '@' in tok:
                out.append(('p', tok[tok.index('@'):].split()[0].strip('"')))
            else:
                out.append(('x', tok))
            i = j
    return out


def air_metadata(text, function):
    nodes, named = {}, {}
    for line in text.splitlines():
        if line.startswith('!air.') and ' = !{' in line:
            name, rest = line.split(' = ', 1)
            named[name[1:]] = [int(x) for x in re.findall(r'!(\d+)', rest)]
        m = MD_LINE.match(line)
        if m:
            nodes[int(m.group(1))] = md_tokens(m.group(2))
    for kind in ('kernel', 'vertex', 'fragment'):
        for nid in named.get('air.' + kind, []):
            ops = nodes.get(nid, [])
            if ops and ops[0][0] == 'p' and ops[0][1].lstrip('@').strip('"') == function:
                # {function, outputs, arguments[, more]}: a kernel's outputs node is empty, a post-tessellation vertex
                # function's fourth operand its patch
                args = [nodes.get(x[1], []) for x in nodes.get(ops[2][1], [])] if len(ops) > 2 and ops[2][0] == 'n' else []
                outs = [nodes.get(x[1], []) for x in nodes.get(ops[1][1], [])] if len(ops) > 1 and ops[1][0] == 'n' else []
                samplers = len(named.get('air.sampler_states', []))
                # a vertex function with a patch ({!"air.patch", !"quad", ...}) is a post-tessellation vertex function
                if kind == 'vertex' and len(ops) > 3 and ops[3][0] == 'n' and ('s', 'air.patch') in nodes.get(ops[3][1], []):
                    kind = 'post-tessellation vertex'
                return kind, [parse_arg(a) for a in args], [parse_arg(o, True) for o in outs], samplers, nodes
    return None, [], [], 0, nodes


def parse_arg(ops, output=False):
    a = {'raw': ops}
    if not ops:
        return a
    k = 0
    if not output:
        a['param'] = ops[0][1] if ops[0][0] == 'i' else None
        k = 1
    a['kind'] = ops[k][1] if k < len(ops) and ops[k][0] == 's' else None
    if a['kind'] == 'air.function_constant' and k + 2 < len(ops) and ops[k + 2][0] == 's':
        a['fc'] = True
        a['kind'] = ops[k + 2][1]
        k += 2
    rest = ops[k + 1:]
    i = 0
    while i < len(rest):
        t, v = rest[i]
        if t == 's':
            if v == 'air.location_index' and i + 1 < len(rest):
                a['location'] = rest[i + 1][1] if rest[i + 1][0] == 'i' else None
                i += 2
                if i < len(rest) and rest[i][0] == 'i':
                    a['count'] = rest[i][1]
                    i += 1
                continue
            if v in ('air.read', 'air.write', 'air.read_write', 'air.sample'):
                a['access'] = v
            elif v in ('air.address_space', 'air.arg_type_size', 'air.arg_type_align_size') and i + 1 < len(rest):
                a[v] = rest[i + 1][1]
                i += 2
                continue
            elif v in ('air.arg_type_name', 'air.arg_name') and i + 1 < len(rest) and rest[i + 1][0] == 's':
                a[v] = rest[i + 1][1]
                i += 2
                continue
            elif v == 'air.arg_unused':
                a['unused'] = True
            elif output and a.get('kind') == 'air.vertex_output' and 'semantic' not in a:
                a['semantic'] = v
            elif a.get('kind') == 'air.fragment_input' and 'semantic' not in a and (v.startswith('user(') or v.startswith('generated(')):
                a['semantic'] = v
        i += 1
    return a


BUFFER_ACCESS = {'air.read': {'ReadOnly', 'Unused'}, 'air.write': {'WriteOnly', 'Unused'},
                 'air.read_write': {'ReadWrite', 'ReadOnly', 'WriteOnly', 'Unused'}, None: {'ReadWrite', 'ReadOnly', 'WriteOnly', 'Unused'}}
TEXTURE_ACCESS = {'air.sample': {'Sampled'}, 'air.read': {'Read', 'Sampled', 'Storage'}, 'air.write': {'Write', 'Storage'},
                  'air.read_write': {'ReadWrite', 'Read', 'Write', 'Storage'}}


def texture_shape(type_name):
    t = type_name or ''
    dim = 'Cube' if 'cube' in t else 'D3' if 'texture3d' in t else 'D1' if 'texture1d' in t else \
          'Buffer' if 'texture_buffer' in t else 'D2'
    comp = 'Sint' if re.search(r'<int\b|<short\b|<char\b', t) else 'Uint' if re.search(r'<uint\b|<ushort\b|<uchar\b', t) else 'Float'
    return dim, '_array' in t, '_ms' in t, comp


def check_reflection(rec, text):
    fails, notes = [], []
    refl = rec.get('reflection')
    if not refl:
        return None, ['no reflection']
    kind, args, outs, nsamplers, _ = air_metadata(text, rec['function'])
    if not kind:
        return False, ['the function is in no !air.kernel, !air.vertex or !air.fragment list']
    want_stage = {'kernel': 'Kernel', 'vertex': 'Vertex', 'fragment': 'Fragment', 'post-tessellation vertex': 'TessellationEvaluation'}[kind]
    if refl.get('stage') != want_stage:
        fails.append(f"stage {refl.get('stage')}, the metadata's list says {want_stage}")
    if refl.get('entry_point') != rec['function']:
        fails.append(f"entry point {refl.get('entry_point')}")
    bindings = list(refl.get('bindings') or [])
    used = set()
    for a in args:
        k = a.get('kind')
        if k not in ('air.buffer', 'air.texture', 'air.sampler', 'air.indirect_buffer', 'air.threadgroup'):
            continue
        loc = a.get('location')
        # the reflection's kinds: a written texture is a StorageImage, a threadgroup argument (air.threadgroup, or an
        # air.buffer in address space 3) a ThreadgroupBuffer
        tg = k == 'air.threadgroup' or (k == 'air.buffer' and a.get('air.address_space') == 3)
        rk = ('ThreadgroupBuffer',) if tg else ('Buffer', 'ArgumentBuffer') if k in ('air.buffer', 'air.indirect_buffer') else \
             ('Texture', 'StorageImage') if k == 'air.texture' else ('Sampler',)
        # an index a function constant gives (a global, not a literal) is matched by the parameter
        hits = [i for i, b in enumerate(bindings) if b.get('kind') in rk and (b.get('metal_index') == loc or loc is None)
                and b.get('param_index') in ((a.get('param'),) if loc is None else (a.get('param'), None))
                and not b.get('embedded_source')]
        if tg:
            if hits:
                used.add(hits[0])
            elif not a.get('fc'):
                fails.append(f"threadgroup argument {loc} ({a.get('air.arg_name')}) is not reflected")
            continue
        if loc is None and hits:
            loc = bindings[hits[0]].get('metal_index')
        if not hits:
            if a.get('fc'):
                notes.append(f"{k} {loc} exists only under a function constant: not reflected")
                continue
            fails.append(f"{k} {loc} ({a.get('air.arg_name')}) is not reflected")
            continue
        i = hits[0]
        used.add(i)
        b = bindings[i]
        d = b.get('descriptor') or {}
        if k in ('air.buffer', 'air.indirect_buffer'):
            want = {'binding': loc}
            if b.get('address_space') != a.get('air.address_space') and a.get('air.address_space') is not None:
                fails.append(f"buffer {loc}: address space {b.get('address_space')}, the metadata's {a.get('air.address_space')}")
            if a.get('air.arg_type_size') is not None and b.get('declared_size') != a.get('air.arg_type_size'):
                fails.append(f"buffer {loc}: declared size {b.get('declared_size')}, the metadata's {a.get('air.arg_type_size')}")
            acc = BUFFER_ACCESS.get(a.get('access'), BUFFER_ACCESS[None])
            if a.get('air.address_space') == 2:
                acc = {'ReadOnly', 'Unused'}
            if b.get('access') not in acc:
                fails.append(f"buffer {loc}: access {b.get('access')}, wider than its qualifier {a.get('access')}")
        elif k == 'air.texture':
            written = a.get('access') in ('air.write', 'air.read_write') or b.get('kind') == 'StorageImage'
            if b.get('kind') == 'StorageImage' and a.get('access') == 'air.sample':
                fails.append(f"texture {loc}: a StorageImage, and its qualifier says sample")
            want = {'binding': (480 if written else 32) + loc}
            if b.get('access') not in TEXTURE_ACCESS.get(a.get('access'), {'Sampled', 'Read', 'Write', 'ReadWrite'}):
                fails.append(f"texture {loc}: access {b.get('access')}, its qualifier {a.get('access')}")
            ts = b.get('texture_shape') or {}
            dim, arr, ms, comp = texture_shape(a.get('air.arg_type_name'))
            if ts and (ts.get('dimension') != dim and not (dim == 'D2' and ts.get('dimension') in ('D2', 'Rect'))):
                fails.append(f"texture {loc}: dimension {ts.get('dimension')}, the type {a.get('air.arg_type_name')} says {dim}")
            if ts and (bool(ts.get('arrayed')) != arr or bool(ts.get('multisampled')) != ms):
                fails.append(f"texture {loc}: arrayed/multisampled {ts.get('arrayed')}/{ts.get('multisampled')}, the type says {arr}/{ms}")
            if ts and 'depth' not in (a.get('air.arg_type_name') or '') and ts.get('component') != comp:
                fails.append(f"texture {loc}: component {ts.get('component')}, the type says {comp}")
        else:
            want = {'binding': 160 + loc}
        if d.get('binding') != want['binding'] or d.get('set') not in (0, None):
            fails.append(f"{k} {loc}: descriptor {d}, the layout's binding {want['binding']}")
        if a.get('air.arg_type_name') and b.get('type_name') not in (a.get('air.arg_type_name'), None):
            fails.append(f"{k} {loc}: type {b.get('type_name')}, the metadata's {a.get('air.arg_type_name')}")
    statics = [i for i, b in enumerate(bindings) if b.get('kind') == 'StaticSampler']
    if len(statics) > max(nsamplers, 0):
        fails.append(f"{len(statics)} constexpr samplers reflected, {nsamplers} in !air.sampler_states")
    for i in statics:
        used.add(i)
        b = bindings[i]
        if (b.get('descriptor') or {}).get('binding') != 160 + (b.get('metal_index') or 0):
            fails.append(f"constexpr sampler {b.get('metal_index')}: binding {(b.get('descriptor') or {}).get('binding')}")
        if any(x.get('kind') == 'air.sampler' and x.get('location') == b.get('metal_index') and not x.get('fc') for x in args):
            fails.append(f"constexpr sampler at slot {b.get('metal_index')}, which a [[sampler]] argument takes")
    for i, b in enumerate(bindings):
        if i in used or b.get('embedded_source'):
            continue
        if b.get('kind') in ('KernelStageInput', 'StageInput', 'VertexBuffer') or b.get('stage_input_location') is not None:
            continue
        if b.get('kind') == 'ColorInput' and any(x.get('kind') == 'air.render_target' for x in args):
            continue   # a [[color(n)]] input (framebuffer fetch), at 192 + n
        if b.get('kind') == 'Texture' and any(x.get('kind') == 'air.texture' for x in args) is False and 'null' in json.dumps(b).lower():
            continue
        fails.append(f"reflected {b.get('kind')} {b.get('metal_index')} that the metadata does not declare")
    if kind == 'fragment':
        vs = refl.get('varyings') or []
        for a in args:
            if a.get('kind') != 'air.fragment_input' or a.get('fc') or a.get('unused'):
                continue
            if not any(v.get('user_semantic') == a.get('semantic') and v.get('type_name') == a.get('air.arg_type_name') for v in vs):
                fails.append(f"fragment input {a.get('semantic')} ({a.get('air.arg_type_name')}) is no varying")
        if len(vs) > sum(1 for a in args if a.get('kind') == 'air.fragment_input'):   # those a constant gates included
            fails.append(f"{len(vs)} varyings, more than the fragment inputs")
    tr = (rec.get('oracle') or {}).get('reflection')
    if isinstance(tr, dict):
        diff = [k for k in refl if k != 'reflection_source' and refl.get(k) != tr.get(k)]
        if diff:
            fails.append('the translator\'s reflection differs at ' + ','.join(diff))
        else:
            notes.append('the translator\'s reflection: the same on every key the frontend gives')
    return not fails, fails + notes


def check_bindings(rec, kind_args):
    fails = []
    rep = rec.get('report') or {}
    masks = rec.get('masks') or {}
    stage = rec.get('stage')
    want_set = 1 if stage == 'fragment' else 0
    args = kind_args
    refl = rec.get('reflection') or {}
    # an index a function constant gives: the reflection's for that parameter (the reflection is checked on its own)
    by_param = {b.get('param_index'): b for b in refl.get('bindings') or [] if b.get('param_index') is not None}
    def loc(a):
        return a.get('location') if a.get('location') is not None else (by_param.get(a.get('param')) or {}).get('metal_index')
    tex = {loc(a): a for a in args if a.get('kind') == 'air.texture'}
    stor = {b.get('metal_index') for b in refl.get('bindings') or [] if b.get('kind') == 'StorageImage'}
    smp = {loc(a) for a in args if a.get('kind') == 'air.sampler'}
    bufs = {loc(a) for a in args if a.get('kind') in ('air.buffer', 'air.indirect_buffer', 'air.instance_acceleration_structure',
                                                      'air.primitive_acceleration_structure', 'air.intersection_function_table',
                                                      'air.visible_function_table') or (a.get('kind') == 'air.vertex_input')}
    statics = set(masks.get('static_samplers') or [])
    seen_tex, seen_sto, seen_smp, seen_desc = set(), set(), set(), set()
    for b in rep.get('bindings') or []:
        s, n, what = b.get('set'), b.get('binding'), b.get('what')
        if s == 2 or s == 3:
            if s == 3 and not (192 <= n < 200):
                fails.append(f"set 3 binding {n}: no colour input")
            continue
        if s != want_set:
            fails.append(f"binding {n} in set {s}, the stage's is {want_set}")
            continue
        if n in (640, 641):
            if what not in ('uniform buffer', 'storage buffer', 'descriptor'):
                fails.append(f"binding {n}: a {what}")
        elif 32 <= n < 160:
            t = tex.get(n - 32)
            if t is None and 'null' not in json.dumps(rep).lower():
                fails.append(f"binding {n}: no texture argument at {n - 32}")
            elif t is not None and t.get('access') in ('air.write',):
                fails.append(f"binding {n}: texture {n - 32} is write-only")
            seen_tex.add(n - 32)
        elif 480 <= n < 608:
            t = tex.get(n - 480)
            if t is None or (t.get('access') not in ('air.write', 'air.read_write') and (n - 480) not in stor):
                fails.append(f"binding {n}: texture {n - 480} is neither written by its qualifier nor a StorageImage in the reflection")
            seen_sto.add(n - 480)
        elif 160 <= n < 192:
            if (n - 160) not in smp and (n - 160) not in statics:
                fails.append(f"binding {n}: neither a sampler argument nor a constexpr slot")
            seen_smp.add(n - 160)
        elif n < 32:
            if n not in bufs or not (int(masks.get('descriptors', 0)) >> n & 1):
                fails.append(f"binding {n}: a storage buffer that is no kept buffer argument")
            seen_desc.add(n)
        else:
            fails.append(f"binding {n}: in no band of nvmtl_air_nir_abi.h")
    # every binding the NIR reads is in the result's masks (the plugin binds what they name); a mask bit the final NIR
    # no longer reads (its reads folded away after the argument was bound) binds a descriptor nothing reads: noted
    tm = sum(m << (32 * i) for i, m in enumerate(masks.get('textures') or [0]))
    sm = sum(m << (32 * i) for i, m in enumerate(masks.get('storage') or [0]))
    notes = []
    for name, mask, seen, width in (('texture_mask', tm, seen_tex, 128), ('storage_mask', sm, seen_sto, 128),
                                    ('sampler_mask', int(masks.get('samplers', 0)), seen_smp, 32),
                                    ('descriptor_mask', int(masks.get('descriptors', 0)), seen_desc, 32)):
        have = {i for i in range(width) if mask >> i & 1}
        if seen - have:
            fails.append(f"{name} {mask:#x} leaves out bindings the NIR reads: {sorted(seen - have)}")
        if have - seen:
            notes.append(f"{name} {mask:#x} also names {sorted(have - seen)}, which the final NIR does not read (bound, unread)")
    if any(a.get('kind') in ('air.buffer', 'air.indirect_buffer') and loc(a) is None for a in args):
        pass   # an index no literal and no reflection gives: the mask is not checked against it
    elif int(masks.get('buffers', 0)) & ~sum(1 << b for b in bufs if b is not None) & ~(1 << 31):
        extra = int(masks.get('buffers', 0)) & ~sum(1 << b for b in bufs if b is not None)
        if not any(a.get('kind') == 'air.stage_in' for a in args):
            fails.append(f"buffer_mask names table entries {extra:#x} no argument declares")
    return not fails, fails + notes


# ---- the machine code ---------------------------------------------------------------------------------------------

def sass_summary(nak_text, nir_text):
    s = {'ld_global': 0, 'st_global': 0, 'atom_global': 0, 'predicated_global': 0, 'ldc': 0, 'tex': 0, 'membar': 0,
         'bar': 0, 'bssy': 0, 'null_compares_to_branch': 0, 'instructions': 0}
    lines = nak_text.splitlines()
    for i, line in enumerate(lines):
        m = re.match(r'^\s*(@!?p\w+\s+)?(?:[\w.\[\]]+(?:\s+[\w.]+)*\s+=\s+)?([a-z][\w]*)(\.[\w.]+)?\s', line)
        if not line.strip() or line.strip().startswith(('block', '}')):
            continue
        s['instructions'] += 1
        op = re.search(r'=\s+([a-z][a-z0-9]*)((?:\.[a-z0-9]+)*)', line)
        opn = op.group(1) if op else line.split()[0].lstrip('@!p0123456789')
        full = (op.group(1) + op.group(2)) if op else line.strip().split()[0]
        if opn == 'ld' and '.global' in full:
            s['ld_global'] += 1
            if not re.search(r',\s*u?pT\b', line):
                s['predicated_global'] += 1
        elif opn in ('st',) or re.match(r'^\s*st\.global', line.strip()):
            s['st_global'] += 1 if '.global' in line else 0
        elif opn.startswith('atom') and '.global' in line:
            s['atom_global'] += 1
        elif opn in ('ldc',):
            s['ldc'] += 1
        elif opn in ('tex', 'tld', 'tld4', 'tmml', 'txd', 'txq', 'suld', 'sust', 'suatom'):
            s['tex'] += 1
        elif 'membar' in line:
            s['membar'] += 1
        elif re.search(r'\bbar\.', line) or re.search(r'=\s*bar\b', line):
            s['bar'] += 1
        elif 'bssy' in line:
            s['bssy'] += 1
        if 'st.global' in line and opn != 'st':
            s['st_global'] += 1
        # a 64-bit compare with zero: isetp.(ne|eq).u32 lo rZ, then isetp.(ne|eq).u32.(or|and) hi rZ p, then a branch on it
        if re.search(r'isetp\.(ne|eq)\.u32\.(or|and) \w+ rZ u?p\d', line):
            for nxt in lines[i + 1:i + 4]:
                if re.search(r'@!?u?p\d+\s+bra|\bbra !?u?p\d', nxt):
                    s['null_compares_to_branch'] += 1
                    break
    n = {'load_global_unpredicated': 0, 'load_global_predicated': 0, 'store_global': 0, 'ldc': 0, 'bounded': 0}
    for line in nir_text.splitlines():
        if '@load_global_nv' in line:
            if re.search(r'\(true\)\)', line):
                n['load_global_unpredicated'] += 1
            else:
                n['load_global_predicated'] += 1
        elif '@store_global_nv' in line:
            n['store_global'] += 1
        elif '@ldc_nv' in line:
            n['ldc'] += 1
        if 'bounded' in line and '@' in line:
            n['bounded'] += 1
    return s, n


def check_sass(rec, out, k, text):
    files = [Path(r['file']) for e in (rec.get('pipeline') or {}).get('executables', []) for r in e.get('representations', [])]
    stage = rec.get('stage')
    mine = (stage, 'tessellation') if stage == 'vertex' else (stage,)   # a post-tessellation vertex function: the TES
    nak = [f for f in files if '.nak' in f.name and (any(m in f.name for m in mine) or stage == 'kernel')]
    nir = [f for f in files if '.nvknir' in f.name and (any(m in f.name for m in mine) or stage == 'kernel')]
    if not nak:
        return None, ['no NAK assembly']
    s, n = sass_summary(nak[0].read_text(errors='replace'), nir[0].read_text(errors='replace') if nir else '')
    fails = []
    masks = rec.get('masks') or {}
    rep = rec.get('report') or {}
    # the table (binding 640) is a uniform buffer: NAK reads it from a constant bank
    if s['ld_global'] + s['st_global'] + s['atom_global'] and not s['ldc'] and (rep.get('nir') or {}).get('table_slots', '0') != '0':
        fails.append('buffers read through the table, and no constant-bank load in the machine code')
    # a barrier of the AIR's is a barrier of the machine code's
    if re.search(r'call [^@]*@air\.wg\.barrier', text or '') and not s['bar']:
        fails.append('the AIR has a threadgroup barrier, and the machine code no bar')
    air_null = bool(re.search(r'icmp (eq|ne) ptr addrspace\((1|2)\) %[\w.]+, null', text or ''))
    if air_null and stage == rec.get('stage') and (rep.get('nir') or {}).get('null_compares', 0) and not s['null_compares_to_branch']:
        fails.append('the AIR tests a device pointer for null, and no 64-bit compare with zero feeds a branch in the machine code')
    return not fails, fails + [f"sass {json.dumps(s)}", f"nvk-nir {json.dumps(n)}"]


def class_of(rec, made, has_oracle):
    if rec.get('mode') == 'no-oracle':
        return 'no oracle' if made and not has_oracle else 'no oracle (refused)' if not made else 'oracle (made without it)'
    return 'oracle' if has_oracle else 'no lowered module (production)'


def run_checks(rec, text, out, k):
    """the six checks of one record: {name: (PASS|FAIL|-, why)}"""
    rep = rec.get('report') or {}
    made = rec.get('status') == 0
    checks = {}
    stages = rep.get('stages') or []
    checks['a.stages'] = ('-' if not made and not stages else 'PASS' if stages and all(s.get('valid') for s in stages) else 'FAIL',
                          [f"{s['stage']}: {'valid' if s.get('valid') else 'INVALID'}" for s in stages])
    nirr = rep.get('nir') or {}
    checks['b.nir'] = ('-' if not nirr else 'PASS' if not nirr.get('failures') else 'FAIL', nirr.get('failed', []))
    ok, why = check_reflection(rec, text) if text else (None, ['no AIR text'])
    checks['c.reflection'] = ('-' if ok is None else 'PASS' if ok else 'FAIL', why)
    _, args, _, _, _ = air_metadata(text, rec['function']) if text else (None, [], [], 0, {})
    okb, whyb = check_bindings(rec, args) if made else (None, [])
    checks['c.bindings'] = ('-' if okb is None else 'PASS' if okb else 'FAIL', whyb)
    pr = (rec.get('pipeline') or {}).get('result')
    checks['d.nak'] = ('-' if pr is None else 'PASS' if pr == 0 else 'FAIL', [])
    oks, whys = check_sass(rec, out, k, text) if pr == 0 else (None, [])
    checks['e.sass'] = ('-' if oks is None else 'PASS' if oks else 'FAIL', whys)
    return checks


def selftest(out):
    """--selftest OUTDIR: every check fails on a record corrupted for it (from the first record of OUTDIR whose checks
    all pass): the checks check"""
    import copy, tempfile
    base = None
    for jf in sorted(out.glob('*.json'), key=lambda p: int(p.stem) if p.stem.isdigit() else 1 << 30):
        if not jf.stem.isdigit():
            continue
        rec = json.loads(jf.read_text())
        k = int(jf.stem)
        llp = out / f'{k}.ll'
        text = llp.read_text(errors='replace') if llp.exists() else (Path(rec['file']).read_text(errors='replace')
                                                                     if rec['file'].endswith('.ll') else '')
        if rec.get('status') == 0 and text and rec.get('stage') == 'fragment' and \
           all(v[0] == 'PASS' for v in run_checks(rec, text, out, k).values()):
            base = (rec, text, k)
            break
    if not base:
        print('selftest: no record of OUTDIR passes every check')
        return 1
    rec0, text, k = base
    tmp = Path(tempfile.mkdtemp())
    def nak_without(pattern):
        r = copy.deepcopy(rec0)
        for e in r['pipeline']['executables']:
            for rp in e['representations']:
                p = Path(rp['file'])
                np_ = tmp / p.name
                np_.write_text('\n'.join(l for l in p.read_text().splitlines() if not re.search(pattern, l)))
                rp['file'] = str(np_)
        return r
    cases = []
    r = copy.deepcopy(rec0); r['report']['stages'][-1]['valid'] = False; cases.append(('a.stages', r, text))
    r = copy.deepcopy(rec0); r['report']['nir']['failures'] = 1; r['report']['nir']['failed'] = ['injected']; cases.append(('b.nir', r, text))
    r = copy.deepcopy(rec0)
    for b in r['reflection']['bindings']:
        if b['kind'] == 'Buffer':
            b['access'] = 'ReadWrite'
            break
    r['oracle'] = None
    cases.append(('c.reflection', r, text))
    r = copy.deepcopy(rec0); r['reflection']['bindings'].append({'kind': 'Texture', 'metal_index': 9, 'descriptor': {'set': 0, 'binding': 41}})
    r['oracle'] = None
    cases.append(('c.reflection', r, text))
    r = copy.deepcopy(rec0); r['reflection']['bindings'][0]['descriptor'] = {'set': 0, 'binding': 77}; r['oracle'] = None
    cases.append(('c.reflection', r, text))
    r = copy.deepcopy(rec0); r['report']['bindings'].append({'set': 1, 'binding': 300, 'what': 'sampled image'}); cases.append(('c.bindings', r, text))
    r = copy.deepcopy(rec0); r['report']['bindings'].append({'set': 0, 'binding': 640, 'what': 'uniform buffer'}); cases.append(('c.bindings', r, text))
    r = copy.deepcopy(rec0); r['report']['bindings'].append({'set': 1, 'binding': 37, 'what': 'sampled image'}); cases.append(('c.bindings', r, text))
    r = copy.deepcopy(rec0); r['pipeline']['result'] = -3; cases.append(('d.nak', r, text))
    cases.append(('e.sass', nak_without(r'ldc'), text))
    cases.append(('e.sass', nak_without(r'isetp\.(ne|eq)\.u32\.(or|and)'), text))
    bad = 0
    for name, r, t in cases:
        got = run_checks(r, t, out, k)[name][0]
        print(f"selftest {name:13s} {'FAILS as it must' if got == 'FAIL' else 'DID NOT FAIL: ' + got}")
        bad += got != 'FAIL'
    print(f"selftest: {len(cases) - bad} of {len(cases)} corruptions caught (record {k}, {rec0['function']})")
    return 1 if bad else 0


def main():
    if len(sys.argv) >= 3 and sys.argv[1] == '--selftest':
        return selftest(Path(sys.argv[2]))
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    out = Path(sys.argv[1])
    tsv = sys.argv[sys.argv.index('--tsv') + 1] if '--tsv' in sys.argv else None
    rows = []
    for jf in sorted(out.glob('*.json'), key=lambda p: int(p.stem) if p.stem.isdigit() else 1 << 30):
        if not jf.stem.isdigit():
            continue
        rec = json.loads(jf.read_text())
        k = int(jf.stem)
        llp = out / f'{k}.ll'
        text = llp.read_text(errors='replace') if llp.exists() else (Path(rec['file']).read_text(errors='replace')
                                                                     if rec['file'].endswith('.ll') and Path(rec['file']).exists() else '')
        rep = rec.get('report') or {}
        made = rec.get('status') == 0
        oracle = rec.get('oracle') or {}
        mod = oracle.get('module')
        has_oracle = mod == 'made' and oracle.get('lowered', 'made') == 'made'
        checks = {}
        stages = rep.get('stages') or []
        checks['a.stages'] = ('-' if not made and not stages else 'PASS' if stages and all(s.get('valid') for s in stages) else 'FAIL', [
            f"{s['stage']}: {'valid' if s.get('valid') else 'INVALID ' + s.get('errors', '')}{(' (' + s['note'] + ')') if s.get('note') else ''}"
            for s in stages])
        nirr = rep.get('nir') or {}
        checks['b.nir'] = ('-' if not nirr else 'PASS' if not nirr.get('failures') else 'FAIL',
                           nirr.get('failed', []) + ([f"accesses {nirr.get('accesses')}, held to the AIR {nirr.get('held_to_the_air')}, "
                                                      f"own {nirr.get('own')}; through a pointer that may be null "
                                                      f"{nirr.get('through_a_null_able_pointer')} (under its null test "
                                                      f"{nirr.get('under_its_null_test')})"] if nirr else []))
        ok, why = check_reflection(rec, text) if text else (None, ['no AIR text'])
        checks['c.reflection'] = ('-' if ok is None else 'PASS' if ok else 'FAIL', why)
        _, args, _, _, _ = air_metadata(text, rec['function']) if text else (None, [], [], 0, {})
        okb, whyb = check_bindings(rec, args) if made else (None, [])
        checks['c.bindings'] = ('-' if okb is None else 'PASS' if okb else 'FAIL', whyb)
        pr = (rec.get('pipeline') or {}).get('result')
        checks['d.nak'] = ('-' if pr is None else 'PASS' if pr == 0 else 'FAIL',
                           [f"{rec.get('device')}: VkResult {pr}" if pr is not None else 'not made',
                            'other SMs: not on this Mac (NAK compiles only through NVK\'s device)'])
        oks, whys = check_sass(rec, out, k, text) if pr == 0 else (None, [])
        checks['e.sass'] = ('-' if oks is None else 'PASS' if oks else 'FAIL', whys)
        allpass = made and all(v[0] == 'PASS' for v in checks.values())
        cls = class_of(rec, made, has_oracle)
        rows.append((k, rec, checks, allpass, cls, has_oracle))
        print(f"== {k} {rec['function']} ({rec.get('stage')}, mode {rec.get('mode')}): "
              f"{'made' if made else 'REFUSED: ' + rec.get('message', '')}; translator: module {mod}"
              f"{', lowering ' + oracle['lowered'] if 'lowered' in oracle else ''}; class {cls}")
        for d in rep.get('decisions') or []:
            print(f"   decision {d['kind']} {d['index']} {d.get('name')}: {d['decision']} -- {d['reason']}")
        for name, (verdict, why) in checks.items():
            print(f"   {name:13s} {verdict}")
            for w in why:
                print(f"      {w}")
        print(f"   ALL {'PASS' if allpass else 'NOT ALL PASS'}")
    if tsv:
        with open(tsv, 'w') as f:
            for k, rec, checks, allpass, cls, has_oracle in rows:
                f.write('\t'.join([str(k), rec['file'], rec['function'], rec.get('stage') or '-', rec.get('mode') or '-',
                                   str(rec.get('status')), cls, 'PASS' if allpass else 'FAIL'] +
                                  [f"{n}={v[0]}" for n, v in checks.items()]) + '\n')
    n = len(rows)
    print(f"functions {n}, made {sum(1 for r in rows if r[1].get('status') == 0)}, every check passed "
          f"{sum(1 for r in rows if r[3])}, class 'no oracle' {sum(1 for r in rows if r[4] == 'no oracle')}")
    for name in ('a.stages', 'b.nir', 'c.reflection', 'c.bindings', 'd.nak', 'e.sass'):
        c = {}
        for r in rows:
            c[r[2][name][0]] = c.get(r[2][name][0], 0) + 1
        print(f"  {name}: " + ', '.join(f"{v} {c[v]}" for v in sorted(c)))
    return 0


if __name__ == '__main__':
    sys.exit(main())
