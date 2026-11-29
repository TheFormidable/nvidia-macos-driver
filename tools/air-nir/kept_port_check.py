# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept_port_check.py SWEEP.tsv [FACTS.tsv ASKED-SWEEP.tsv] (round 16): the road's own kept-buffer decisions against the
# translator's, for every function a sweep (sweep.py --reflect, AIRSWEEP_KEPT_ALL=1) went through.
#   SWEEP.tsv: KSELF lines (a function whose kept set the road decided, its mask and the translator's lowered module's)
#              and DSC lines (a function that still asks: the translator's module decides, the retry);
#   FACTS.tsv, ASKED-SWEEP.tsv (optional): kept_facts.py's verdicts of the translator's own modules (round 15,
#              w18/b2/facts.tsv) and the sweep that wrote them (w18/b2/asked-sweep.tsv: which module is which function):
#              every road decision is checked against them too, buffer by buffer.
# Prints: decided by the road (same / different), still on the retry (by the translator's verdict class), and exits 1 on
# any difference.
import collections, sys

def main():
    sweep = sys.argv[1]
    decided, retry = {}, {}
    for line in open(sweep):
        f = line.rstrip("\n").split("\t")
        if f[0] == "KSELF" and len(f) >= 5:
            # KSELF file function stage "frontend M translator K [bits] gG SAME|DIFFERENT|ERR"
            w = f[4].split()
            decided[(f[1], f[2])] = (int(w[1], 16), int(w[3], 16), w[-1])
        elif f[0] == "DSC" and len(f) >= 5:
            w = f[4].split()   # wanted W kept K status S
            if w[1] not in ("0", "0x0"):
                retry[(f[1], f[2])] = (int(w[1], 16), w[3])
    facts = {}
    if len(sys.argv) > 3:
        spv_of, cur = {}, None
        for line in open(sys.argv[3]):
            f = line.rstrip("\n").split("\t")
            if f[0] == "BEGIN":
                cur = [f[1], None]
            elif f[0] == "SPV":
                cur[1] = f[1].split("/")[-1]
            elif f[0] == "DSC":
                spv_of[(f[1], f[2])] = cur[1]
        rows = collections.defaultdict(dict)
        for line in open(sys.argv[2]):
            f = line.rstrip("\n").split("\t")
            if len(f) >= 6:
                rows[f[0].split("/")[-1]][int(f[1][1:])] = f[2] == "KEPT"
        facts = {key: rows.get(sp, {}) for key, sp in spv_of.items()}
    bad = 0
    same = diff = 0
    for key, (road, tr, verdict) in sorted(decided.items()):
        ok = verdict == "SAME" and road == tr
        if key in facts:
            kept = sum(1 << b for b, k in facts[key].items() if k)
            if kept != road:
                ok = False
                print("FACTS DIFFERENT\t%s\t%s\troad %#x facts %#x" % (key[0], key[1], road, kept))
        if ok:
            same += 1
        else:
            diff += 1
            print("DIFFERENT\t%s\t%s\troad %#x translator %#x %s" % (key[0], key[1], road, tr, verdict))
    print("decided by the road: %d (equal %d, different %d)" % (same + diff, same, diff))
    print("still on the retry: %d" % len(retry))
    return 1 if diff else 0

if __name__ == "__main__":
    sys.exit(main())
