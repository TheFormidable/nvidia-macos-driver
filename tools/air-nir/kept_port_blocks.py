#!/usr/bin/env python3
# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# kept_port_blocks.py DEBUG.txt [N] (round 18): over an airsweep debug run (NVMTL_AIR_NIR_DEBUG=1
# METAL2VULKAN_RETRY_DEBUG=1; its KSELF, DSC, RFL, "function-constant folding", "k18 blocks" and "planner:" lines), every
# request whose frontend printed its view of the function-constant folding ("air-nir: k18 blocks", per function kept: its kept blocks and the switches left) and
# whose translator planned its functions (METAL2VULKAN_RETRY_DEBUG "planner: function=... blocks=N"): the view's blocks
# against the planner's where no switch is left (the planner counts after its switch ladders), and a planned function the
# view drops (prune_unreachable_function_bodies). Strict for the requests the road decided (KSELF): a mismatch there is an
# error; for the ones still asking (DSC) it is listed apart (the text inliners merge helpers into the entry first, a
# module the port refuses). Lines: a request's view comes before its planner lines, its RFL line ends it.
import re, sys, collections
view, plan, out = {}, {}, collections.Counter()
bad, info = [], []
for line in open(sys.argv[1], errors="replace"):
    m = re.search(r"air-nir: k18 blocks function=(\S+) blocks=(\d+) switches=(\d+)", line)
    if m:
        view[m.group(1)] = (int(m.group(2)), int(m.group(3)))
        continue
    if "function-constant folding" in line:
        view = {}
        continue
    m = re.search(r"planner: function=(\S+) blocks=(\d+) mode=(\S+)", line)
    if m:
        plan.setdefault(m.group(1), int(m.group(2)))
        continue
    if line.startswith("RFL"):
        view, plan = {}, {}
        continue
    if line.startswith("KSELF") or line.startswith("DSC"):
        f = line.rstrip("\n").split("\t")
        decided = line.startswith("KSELF")
        if decided:
            out["KSELF " + f[-1].split()[-1]] += 1
        if not (view and plan):
            continue
        out["requests compared (%s)" % ("decided" if decided else "asking")] += 1
        sink = bad if decided else info
        for fn, nb in plan.items():
            if fn not in view:
                sink.append("%s %s: planned %d blocks, the view drops the function" % (f[2], fn, nb))
            elif view[fn][1]:
                out["functions with a switch left, not compared"] += 1
            elif view[fn][0] != nb:
                sink.append("%s %s: view %d blocks, planner %d" % (f[2], fn, view[fn][0], nb))
            else:
                out["functions equal (%s)" % ("decided" if decided else "asking")] += 1
for b in bad[:40]:
    print("MISMATCH", b)
for b in info[:int(sys.argv[2]) if len(sys.argv) > 2 else 0]:
    print("asking:", b)
print("mismatches on decided requests", len(bad), "| on asking ones", len(info))
for k, v in sorted(out.items()):
    print(v, k)
