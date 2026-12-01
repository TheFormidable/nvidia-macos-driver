# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# k23_block_check.py GRAMMAR.json LOG (round 23, piece 1): the block types the kept-buffer port decided a buffer by
# (nvk_air_to_nir.c air_k23_no_rta, its "air-nir: k23 buffer B block T: no runtime array" lines under
# NVMTL_AIR_NIR_DEBUG=1), against the translator's own module for the same record: LOG is airsweep's output (stdout
# and stderr together) run with AIRSWEEP_SPV_DIR, so each record's BEGIN line is followed by the port's lines and the
# SPV line of the translator's module. For each decided buffer, the StorageBuffer variables at set 0, binding B of
# that module: every one's pointee printed as the port prints a type (h f i8..i64, vN<e>, [N x e], [rt x e] for a
# runtime array, {a,b}) must be T, with no runtime array (rt=0: kept_roots never keeps it).
#   MESA_SHADER_CACHE_DISABLE=true NVMTL_AIR_NIR_DEBUG=1 AIRSWEEP_KEPT_ALL=1 AIRSWEEP_SPV_DIR=DIR airsweep --reflect
#     NVK LLVM XLATE LIST > LOG 2>&1; k23_block_check.py GRAMMAR LOG
# Prints one line per decided buffer (ok or DIFF) and a summary; exits 1 on a difference or a buffer without a module.
import os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kept_facts as kf

OPN = dict(TypeInt=21, TypeFloat=22, TypeVector=23, TypeArray=28, TypeRuntimeArray=29, TypeStruct=30, TypePointer=32,
           Variable=59, Decorate=71, Constant=43)

def type_str(defs, ty, depth=0):
    t = defs.get(ty)
    if t is None or depth > 32: return "?"
    op, rt, rid, operands = t
    if op == OPN["TypeFloat"]: return {16: "h", 32: "f", 64: "d"}.get(operands[0][1], "?")
    if op == OPN["TypeInt"]: return "i%d" % operands[0][1]
    if op == OPN["TypeVector"]: return "v%d%s" % (operands[1][1], type_str(defs, operands[0][1], depth + 1))
    if op == OPN["TypeArray"]:
        c = defs.get(operands[1][1])
        n = c[3][0][1][0] if c and c[0] == OPN["Constant"] else "?"
        return "[%s x %s]" % (n, type_str(defs, operands[0][1], depth + 1))
    if op == OPN["TypeRuntimeArray"]: return "[rt x %s]" % type_str(defs, operands[0][1], depth + 1)
    if op == OPN["TypeStruct"]: return "{" + ",".join(type_str(defs, v, depth + 1) for k, v in operands) + "}"
    return "?"

def blocks(path, ops, kinds):
    w = open(path, "rb").read()
    import struct
    words = struct.unpack("<%dI" % (len(w) // 4), w[:len(w) // 4 * 4])
    insts = kf.decode(words, ops, kinds)
    defs, binding, dset = {}, {}, {}
    for ins in insts:
        op, rt, rid, operands = ins
        if op == OPN["Decorate"] and len(operands) >= 3:
            if operands[1][1] == kf.DEC_BINDING: binding[operands[0][1]] = operands[2][1]
            if operands[1][1] == kf.DEC_SET: dset[operands[0][1]] = operands[2][1]
        elif rid is not None and rid not in defs:
            defs[rid] = ins
    out = {}
    for rid, (op, rt, _, operands) in defs.items():
        if op != OPN["Variable"] or not operands or operands[0] != ("StorageClass", kf.SC_STORAGE_BUFFER): continue
        if dset.get(rid) != 0: continue
        p = defs.get(rt)
        if not p or p[0] != OPN["TypePointer"]: continue
        out.setdefault(binding.get(rid), []).append(type_str(defs, p[3][1][1]))
    return out

def main():
    ops, kinds = kf.load_grammar(sys.argv[1])
    recs = []
    cur = None
    for line in open(sys.argv[2], errors="replace"):
        line = line.rstrip("\n")
        if line.startswith("BEGIN\t"):
            cur = {"rec": line.split("\t", 1)[1], "k23": [], "spv": []}
            recs.append(cur)
        elif cur is None:
            continue
        else:
            m = re.match(r"air-nir: k23 buffer (\d+) block (.*): no runtime array( \(every GEP at its first element\))?$", line)
            if m: cur["k23"].append((int(m.group(1)), m.group(2)))
            if line.startswith("SPV\t"): cur["spv"].append(line.split("\t", 1)[1])
    n = bad = 0
    for r in recs:
        for b, t in r["k23"]:
            n += 1
            if not r["spv"]:
                bad += 1; print("NOMODULE\t%s\tb%d\t%s" % (r["rec"], b, t)); continue
            ok = True; seen = []
            for path in r["spv"]:
                got = blocks(path, ops, kinds).get(b, [])
                seen += got
                ok &= bool(got) and all(g == t and "[rt x" not in g for g in got)
            if not ok: bad += 1
            print("%s\t%s\tb%d\tport %s\ttranslator %s" % ("ok" if ok else "DIFF", r["rec"], b, t, " ".join(seen) or "-"))
    print("decided by block type %d, different %d" % (n, bad))
    sys.exit(1 if bad else 0)

if __name__ == "__main__":
    main()
