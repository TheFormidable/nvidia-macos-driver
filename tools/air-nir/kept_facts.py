# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept_facts.py GRAMMAR.json SPV... (round 15): for each translator module given (airsweep AIRSWEEP_SPV_DIR files: the
# SPIR-V the plugin gets, before the lowering), the facts the translator's wrapper reads to keep a buffer as a
# storage-buffer descriptor (translator/wrapper/src/buffer_addresses.rs kept_roots, read line for line), and which of
# them decided each buffer:
#   one line per StorageBuffer root at set 0 below binding 32, tab-separated:
#   "<file>\tb<binding>\t<KEPT|not>\trt=<0|1>\tneeds=<chain id:index id:cause or ->\tbad=<op@operand or ->"
#   cause: what data_dependent found first on that index (load:<storage class>, image op, call, budget, phi)
# Operands are read by the SPIR-V grammar given (rspirv's Operand::IdRef only: IdScope and IdMemorySemantics operands
# are not ids to it, an OpPhi's operands are value, label pairs), so the walk is the wrapper's.
import json, struct, sys

def load_grammar(path):
    g = json.load(open(path))
    kinds = {k["kind"]: k for k in g["operand_kinds"]}
    ops = {}
    for i in g["instructions"]:
        ops[i["opcode"]] = i
    return ops, kinds

def decode(words, ops, kinds):
    """[(opcode, result_type, result_id, [(kind, value)])] for every instruction after the header"""
    out = []
    i = 5
    while i < len(words):
        n = words[i] >> 16; op = words[i] & 0xffff
        if n == 0: raise ValueError("zero-length instruction")
        w = words[i + 1:i + n]
        g = ops.get(op)
        rt = rid = None; operands = []
        if g is None:
            out.append((op, None, None, [("?", x) for x in w])); i += n; continue
        k = 0
        def take_kind(kind, k):
            """decode one operand of kind at w[k]; returns (list of (kind, value)), new k"""
            res = []
            if k >= len(w): return res, k
            kd = kinds.get(kind, {})
            cat = kd.get("category")
            if kind in ("LiteralString",):
                b = b"";
                while k < len(w):
                    x = struct.pack("<I", w[k]); k += 1; b += x
                    if 0 in x: break
                res.append((kind, b.split(b"\0")[0].decode(errors="replace")))
                return res, k
            if kind == "LiteralContextDependentNumber":
                # the rest of the words (OpConstant, OpSpecConstant): a literal
                res.append((kind, tuple(w[k:]))); return res, len(w)
            if kind == "PairIdRefIdRef":
                res += [("IdRef", w[k]), ("IdRef", w[k + 1])]; return res, k + 2
            if kind == "PairLiteralIntegerIdRef":
                res += [("LiteralInteger", w[k]), ("IdRef", w[k + 1])]; return res, k + 2
            if kind == "PairIdRefLiteralInteger":
                res += [("IdRef", w[k]), ("LiteralInteger", w[k + 1])]; return res, k + 2
            if cat in ("BitEnum", "ValueEnum"):
                v = w[k]; k += 1
                res.append((kind, v))
                ens = kd.get("enumerants", [])
                if cat == "ValueEnum":
                    sel = [e for e in ens if e["value"] == v or (isinstance(e["value"], str) and int(e["value"], 0) == v)]
                else:
                    sel = []
                    for e in ens:
                        ev = e["value"] if isinstance(e["value"], int) else int(e["value"], 0)
                        if ev and (v & ev) == ev: sel.append(e)
                    sel.sort(key=lambda e: e["value"] if isinstance(e["value"], int) else int(e["value"], 0))
                for e in sel:
                    for p in e.get("parameters", []):
                        r2, k = take_kind(p["kind"], k); res += r2
                return res, k
            res.append((kind, w[k])); return res, k + 1
        for o in g.get("operands", []):
            kind = o["kind"]; q = o.get("quantifier")
            if kind == "IdResultType":
                rt = w[k]; k += 1; continue
            if kind == "IdResult":
                rid = w[k]; k += 1; continue
            if q == "*":
                while k < len(w):
                    r2, k = take_kind(kind, k); operands += r2
            elif q == "?":
                if k < len(w):
                    r2, k = take_kind(kind, k); operands += r2
            else:
                r2, k = take_kind(kind, k); operands += r2
        out.append((op, rt, rid, operands)); i += n
    return out

OP = dict(TypeInt=21, TypeArray=28, TypeRuntimeArray=29, TypeStruct=30, TypePointer=32, Variable=59, Load=61, Store=62,
          AccessChain=65, InBoundsAccessChain=66, PtrAccessChain=67, ArrayLength=68, InBoundsPtrAccessChain=70,
          Decorate=71, CopyObject=83, Phi=245, FunctionCall=57, Function=54, Label=248, AtomicLoad=227,
          ImageRead=98, ImageFetch=95, ImageSampleImplicitLod=87, ImageSampleExplicitLod=88,
          ImageSampleDrefImplicitLod=89, ImageSampleDrefExplicitLod=90, ImageGather=96, ImageDrefGather=97)
SC_INPUT, SC_STORAGE_BUFFER = 1, 12
DEC_BINDING, DEC_SET = 33, 34

def ids(operands):
    return [v for k, v in operands if k == "IdRef"]

def facts(words, ops, kinds):
    insts = decode(words, ops, kinds)
    defs = {}          # global types and values (types_global_values)
    body = []          # function instructions, in order
    in_fn = False
    for ins in insts:
        op, rt, rid, operands = ins
        if op == OP["Function"]: in_fn = True
        if in_fn:
            if op != OP["Function"] and op != 56 and op != OP["Label"] and op != 55: body.append(ins)
            if op == 56: in_fn = False   # OpFunctionEnd
        elif rid is not None and op not in (OP["Decorate"],):
            defs[rid] = ins
    binding, dset = {}, {}
    for op, rt, rid, operands in insts:
        if op == OP["Decorate"] and len(operands) >= 3:
            tgt = operands[0][1]; dec = operands[1][1]
            if dec == DEC_BINDING: binding[tgt] = operands[2][1]
            if dec == DEC_SET: dset[tgt] = operands[2][1]
    sb_types = {}
    for rid, (op, rt, _, operands) in defs.items():
        if op == OP["TypePointer"] and operands[0] == ("StorageClass", SC_STORAGE_BUFFER):
            sb_types[rid] = operands[1][1]
    roots = [(rid, rt, binding.get(rid, 0xffffffff)) for rid, (op, rt, _, operands) in defs.items()
             if op == OP["Variable"] and operands and operands[0] == ("StorageClass", SC_STORAGE_BUFFER)]
    value_types = {rid: rt for op, rt, rid, _ in insts if rid is not None and rt is not None}
    local = {rid: (op, rt, rid, operands) for op, rt, rid, operands in body if rid is not None}

    def holds_rt(ty, depth=0):
        t = defs.get(ty)
        if t is None or depth >= 32: return True
        if t[0] == OP["TypeRuntimeArray"]: return True
        if t[0] in (OP["TypeArray"], OP["TypeStruct"]):
            return any(holds_rt(e, depth + 1) for e in ids(t[3]))
        return False

    def data_dependent(v, seen, budget, why):
        if v in seen: return False
        seen.add(v)
        if budget[0] == 0: why.append("budget"); return True
        budget[0] -= 1
        d = local.get(v)
        if d is None: return False
        op, rt, rid, operands = d
        if op == OP["Load"]:
            p = ids(operands)[0] if ids(operands) else None
            t = defs.get(value_types.get(p)) if p is not None else None
            sc = t[3][0] if t and t[3] else None
            if sc != ("StorageClass", SC_INPUT):
                why.append("load:%s" % (sc[1] if sc else "?")); return True
            return False
        if op in (OP["ImageRead"], OP["ImageFetch"], OP["ImageSampleImplicitLod"], OP["ImageSampleExplicitLod"],
                  OP["ImageSampleDrefImplicitLod"], OP["ImageSampleDrefExplicitLod"], OP["ImageGather"],
                  OP["ImageDrefGather"], OP["AtomicLoad"], OP["FunctionCall"]):
            why.append({OP["FunctionCall"]: "call", OP["AtomicLoad"]: "atomic"}.get(op, "image")); return True
        if op == OP["Phi"]:
            vals = ids(operands)[0::2]
            return any(data_dependent(o, seen, budget, why) for o in vals)
        return any(data_dependent(o, seen, budget, why) for o in ids(operands))

    owner = {r[0]: r[0] for r in roots if r[1] in sb_types and holds_rt(sb_types[r[1]])}
    rt_of = {r[0]: (r[1] in sb_types and holds_rt(sb_types[r[1]])) for r in roots}
    chain = lambda op: op in (OP["AccessChain"], OP["InBoundsAccessChain"], OP["PtrAccessChain"], OP["CopyObject"])
    while True:
        changed = False
        for op, rt, rid, operands in body:
            if not chain(op): continue
            first = operands[0][1] if operands and operands[0][0] == "IdRef" else None
            if first not in owner or rid is None: continue
            if rid not in owner: owner[rid] = owner[first]; changed = True
        if not changed: break
    needs, bad = {}, {}
    for op, rt, rid, operands in body:
        o = ids(operands)
        first = operands[0][1] if operands and operands[0][0] == "IdRef" else None
        root = owner.get(first) if first is not None else None
        if root is None:
            for v in o:
                if v in owner: bad.setdefault(owner[v], "op%d@operand" % op)
            continue
        rest = ids(operands[1:])
        if any(v in owner for v in rest): bad.setdefault(root, "op%d@index-or-value" % op)
        if chain(op):
            seen, budget, why = set(), [96], []
            hit = None
            for x in rest:
                if data_dependent(x, seen, budget, why): hit = x; break
            if hit is not None: needs.setdefault(root, "%d:%d:%s" % (rid or 0, hit, why[-1] if why else "?"))
        elif op in (OP["Load"], OP["Store"], OP["ArrayLength"]):
            pass
        else:
            bad.setdefault(root, "op%d" % op)
    rows = []
    for rid, rt, b in sorted(roots, key=lambda r: r[2]):
        if dset.get(rid) != 0 or b >= 32: continue
        kept = rid in needs and rid not in bad and rt_of.get(rid)
        rows.append((b, "KEPT" if kept else "not", int(bool(rt_of.get(rid))), needs.get(rid, "-"), bad.get(rid, "-")))
    return rows

def main():
    ops, kinds = load_grammar(sys.argv[1])
    for p in sys.argv[2:]:
        b = open(p, "rb").read()
        words = list(struct.unpack("<%dI" % (len(b) // 4), b[:len(b) // 4 * 4]))
        try:
            rows = facts(words, ops, kinds)
        except Exception as e:
            print("%s\tERR\t%s" % (p, e)); continue
        for b_, k, rt, nd, bd in rows:
            print("%s\tb%d\t%s\trt=%d\tneeds=%s\tbad=%s" % (p, b_, k, rt, nd, bd))

if __name__ == "__main__":
    main()
