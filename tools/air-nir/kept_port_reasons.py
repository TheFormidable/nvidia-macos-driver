# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept_port_reasons.py DEBUG.txt [names] (round 16): over an airsweep run with NVMTL_AIR_NIR_DEBUG=1 (its KSELF, DSC and
# "air-nir: kept buffers" lines, stdout and stderr together), every function that asks for kept buffers: decided by the
# road (a KSELF line), or still on the retry (a DSC line with buffers wanted) with the reason the kept-buffer port gave
# at its first request ("not ported: ..."), counted; with a second argument, the function names under each reason.
#   MESA_SHADER_CACHE_DISABLE=true NVMTL_AIR_NIR_DEBUG=1 AIRSWEEP_KEPT_ALL=1 airsweep --reflect NVK LLVM XLATE LIST 2>&1 |
#     grep -E '^KSELF|^DSC|kept buffers:' > DEBUG.txt
import collections, re, sys

def main():
    dbg = []
    out = collections.Counter()
    names = collections.defaultdict(collections.Counter)
    for line in open(sys.argv[1]):
        line = line.rstrip("\n")
        if line.startswith("air-nir: kept buffers"):
            dbg.append(line)
            continue
        if line.startswith("KSELF"):
            out["decided by the road"] += 1
            dbg = []
            continue
        if line.startswith("DSC"):
            f = line.split("\t")
            if len(f) < 5 or f[4] in ("0", "0x0"):
                dbg = []
                continue
            # the first request's line: the retry's own request prints the last one
            first = dbg[-2] if len(dbg) >= 2 else (dbg[-1] if dbg else "")
            m = re.search(r"not ported: ([^)]*)", first)
            why = m.group(1) if m else "(a buffer decided, another not)"
            out[why] += 1
            names[why][re.sub(r"[0-9A-F]{16,}", "", f[2])] += 1
            dbg = []
    for why, n in out.most_common():
        print("%d\t%s" % (n, why))
    if len(sys.argv) > 2:
        for why, c in names.items():
            print("%s: %s" % (why, ", ".join("%s %d" % kv for kv in c.most_common())))

if __name__ == "__main__":
    main()
