# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept_walk.py GRAMMAR.json SPV BINDING (round 21): for every access chain on the StorageBuffer root at BINDING in a
# translator module (an AIRSWEEP_SPV_DIR file), the number of ids its indices reach as kept_facts.py data_dependent
# walks them (no budget) and the first data sources found (loads by storage class, image ops, calls)
import sys, struct
sys.path.insert(0, '/Users/ike/nullmoth-claude/air2nir/src/tools/air-nir')
import kept_facts as K
ops, kinds = K.load_grammar(sys.argv[1])
b = open(sys.argv[2], 'rb').read()
words = list(struct.unpack('<%dI' % (len(b)//4), b))
insts = K.decode(words, ops, kinds)
OP = K.OP
defs = {}; body = []; in_fn = False
for ins in insts:
    op, rt, rid, operands = ins
    if op == OP['Function']: in_fn = True
    if in_fn:
        if op not in (OP['Function'], 56, OP['Label'], 55): body.append(ins)
        if op == 56: in_fn = False
    elif rid is not None and op != OP['Decorate']: defs[rid] = ins
binding = {}
for op, rt, rid, operands in insts:
    if op == OP['Decorate'] and len(operands) >= 3 and operands[1][1] == K.DEC_BINDING: binding[operands[0][1]] = operands[2][1]
want = int(sys.argv[3])
root = [r for r, bb in binding.items() if bb == want and r in defs and defs[r][0] == OP['Variable']][0]
value_types = {rid: rt for op, rt, rid, _ in insts if rid is not None and rt is not None}
local = {rid: ins for ins in body for rid in [ins[2]] if rid is not None}
owner = {root}
for _ in range(10):
    for op, rt, rid, operands in body:
        if op in (65, 66, 67, 83) and operands and operands[0][1] in owner and rid: owner.add(rid)
def reach(v, seen, src):
    if v in seen: return
    seen.add(v)
    d = local.get(v)
    if d is None: return
    op, rt, rid, operands = d
    if op == OP['Load']:
        p = K.ids(operands)[0]; t = defs.get(value_types.get(p)); sc = t[3][0][1] if t else '?'
        if sc != 1: src.append(('load%s' % sc, v, p))
        return
    if op in (98,95,87,88,89,90,96,97,227,57): src.append(('op%d' % op, v)); return
    if op == OP['Phi']:
        for o in K.ids(operands)[0::2]: reach(o, seen, src)
        return
    for o in K.ids(operands): reach(o, seen, src)
for op, rt, rid, operands in body:
    if op in (65, 66, 67) and operands[0][1] in owner:
        seen = set(); src = []
        for x in K.ids(operands[1:]): reach(x, seen, src)
        print(rid, 'n=%d' % len(seen), src[:4])
