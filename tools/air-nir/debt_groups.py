# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# debt_groups.py (round 25): the kept-buffer debt by cause. The debt is a buffer the frontend's own analysis keeps as a
# bounds-checked descriptor where the translator's module does not (sweep.py's KDEBT lines). Each such function is asked
# again alone, with the translator's module written (AIRSWEEP_SPV_DIR) and the frontend's debug lines
# (NVMTL_AIR_NIR_DEBUG=1: "k25 want <mask> in <function> index <k>: <what the pre-pass called data>"), and each debt
# buffer is grouped by
#   the translator's rule that decides "not kept" (kept_facts.py replays buffer_addresses.rs kept_roots line for line):
#     no-rta    the block holds no runtime array (kept_roots' owner filter, holds_runtime_array)
#     no-data   no access-chain index reaches data (data_dependent: phis followed, Input loads, OpFunctionParameter)
#     bad-use   a pointer of the root reaches a call, phi, select, a store of the pointer, ...
#     no-root   no StorageBuffer variable at that binding in the translator's module
#   and the frontend's reason to keep it (the value air_pre_data stopped at: phi, load-local, load-buffer, call <fn>,
#   param, budget, entry-source).
# Used by sweep.py --debt-groups; alone:
#   debt_groups.py AIRSWEEP NVK LLVM XLATE GRAMMAR SWEEP.tsv LIST [--plugin-fc] [--prev PREV.json] [--out OUT.json]
import collections, json, os, re, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

TRANSLATOR_RULE = {
    "no-rta": "the block holds no runtime array (translator/wrapper/src/buffer_addresses.rs:53, holds_runtime_array)",
    "no-data": "no access-chain index reaches data (buffer_addresses.rs:33-46 data_dependent, :74)",
    "bad-use": "a pointer of the root used other than by access chains, loads, stores (buffer_addresses.rs:67-77)",
    "no-root": "no StorageBuffer variable at that binding in the translator's module",
    "?": "the translator's module not read",
}

def facts_of(grammar, spv):
    """{binding: (verdict, rt, needs, bad)} of one translator module, as kept_facts.py prints them"""
    import kept_facts
    out = subprocess.run([sys.executable, kept_facts.__file__, grammar, spv], capture_output=True, text=True)
    res = {}
    for line in out.stdout.splitlines():
        f = line.split("\t")
        if len(f) >= 6 and f[1].startswith("b"):
            res[int(f[1][1:])] = (f[2], f[3], f[4], f[5])
    return res

def translator_rule(fact):
    if fact is None:
        return "no-root"
    verdict, rt, needs, bad = fact
    if rt == "rt=0":
        return "no-rta"
    if bad != "bad=-":
        return "bad-use"
    if needs == "needs=-":
        return "no-data"
    return "?"

def frontend_reason(kind):
    kind = re.sub(r"^param .*", "param", kind)
    kind = re.sub(r"^call (air\.[a-z_]+)\..*", r"call \1", kind)
    return kind

def run(exe, nvk, llvm, xlate, grammar, tsv, list_lines, plugin_fc=False):
    """[(path, name, stage, bit, translator rule, frontend reasons)] for every KDEBT line of tsv"""
    debt = collections.OrderedDict()
    for line in open(tsv):
        f = line.rstrip("\n").split("\t")
        if f[0] == "KDEBT":
            debt[(f[1], f[2])] = True
    if not debt:
        return []
    lines = []
    for l in list_lines:
        f = l.split("\t")
        if len(f) >= 2 and (f[0], f[1]) in debt:
            lines.append(l)
    have = set(tuple(l.split("\t")[:2]) for l in lines)
    lines += ["%s\t%s" % k for k in debt if k not in have]   # a list of paths only: the function by its name
    env = dict(os.environ, MESA_SHADER_CACHE_DISABLE="true", NVMTL_AIR_NIR_DEBUG="1", AIRSWEEP_KEPT_ALL="1",
               AIRSWEEP_GL="1")
    if plugin_fc:
        env["AIRSWEEP_PLUGIN_FC"] = "1"
    rows = []
    with tempfile.TemporaryDirectory() as d:
        env["AIRSWEEP_SPV_DIR"] = d
        for i, l in enumerate(lines):
            lst = os.path.join(d, "one%d.txt" % i)
            open(lst, "w").write(l + "\n")
            p = subprocess.run([exe, "--reflect", nvk, llvm, xlate, lst], capture_output=True, text=True, env=env,
                               errors="replace")
            spv = None
            wants = [w for w in p.stderr.splitlines() if "k25 want" in w]
            for o in p.stdout.splitlines():
                f = o.split("\t")
                if f[0] == "SPV":
                    spv = f[1]
                elif f[0] == "KSELF" and len(f) >= 7:
                    try:
                        fm, tm = int(f[4], 16), int(f[5].split()[0], 16)
                    except ValueError:
                        continue
                    facts = facts_of(grammar, spv) if spv else None
                    for b in range(32):
                        if not ((fm & ~tm) >> b & 1):
                            continue
                        why = set()
                        for w in wants:
                            m = re.search(r"k25 want (0x[0-9a-f]+) in \S+ index \d+: (.*)", w)
                            if m and int(m.group(1), 16) >> b & 1:
                                why.add(frontend_reason(m.group(2)))
                        rule = translator_rule(facts.get(b)) if facts is not None else "?"
                        rows.append((f[1], f[2], f[3], b, rule, ";".join(sorted(why)) or "-"))
                    spv = None
                elif f[0] == "DSC":
                    spv = None
    return rows

def groups(rows):
    g = collections.Counter()
    fns = collections.defaultdict(set)
    for path, name, stage, b, rule, why in rows:
        k = "%s | %s" % (rule, why)
        g[k] += 1
        fns[k].add((path, name))
    return {k: {"buffers": g[k], "functions": len(fns[k])} for k in g}

def report(gr, prev=None, out=sys.stdout):
    total_b = sum(v["buffers"] for v in gr.values())
    print("debt by group (translator's rule | frontend's reason): %d buffers" % total_b, file=out)
    for k, v in sorted(gr.items(), key=lambda kv: -kv[1]["buffers"]):
        d = ""
        if prev is not None:
            pb = prev.get(k, {}).get("buffers", 0)
            d = " (%+d)" % (v["buffers"] - pb) if v["buffers"] != pb else " (=)"
        print("%6d buffers %5d functions  %s%s" % (v["buffers"], v["functions"], k, d), file=out)
    if prev is not None:
        for k, v in sorted(prev.items()):
            if k not in gr:
                print("%6d buffers %5d functions  %s (-%d: none left in this group)" % (0, 0, k, v["buffers"]), file=out)
        pt = sum(v["buffers"] for v in prev.values())
        print("debt change from the last round: %d -> %d buffers%s" % (
            pt, total_b, " -- THE DEBT ROSE: the round's notes must say why" if total_b > pt else ""), file=out)

def main():
    a = sys.argv[1:]
    plugin_fc = "--plugin-fc" in a
    a = [x for x in a if x != "--plugin-fc"]
    prev = outp = None
    if "--prev" in a:
        i = a.index("--prev"); prev = json.load(open(a[i + 1])); del a[i:i + 2]
    if "--out" in a:
        i = a.index("--out"); outp = a[i + 1]; del a[i:i + 2]
    exe, nvk, llvm, xlate, grammar, tsv, lst = a[:7]
    lines = [l.rstrip("\n") for l in open(lst) if l.strip()]
    rows = run(exe, nvk, llvm, xlate, grammar, tsv, lines, plugin_fc)
    for r in rows:
        print("DEBT\t%s\t%s\t%s\tb%d\t%s\t%s" % r)
    gr = groups(rows)
    report(gr, prev)
    if outp:
        json.dump(gr, open(outp, "w"), indent=1, sort_keys=True)

if __name__ == "__main__":
    main()
