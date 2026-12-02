#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# independence.py (round 29): the AIR-to-NIR road's independence from the AIR-to-SPIR-V translator, measured.
#
#   independence.py sweep AIRSWEEP NVK.dylib LLVM.dylib OUT.tsv FILE|@LIST...
#       airsweep --reflect with AIRSWEEP_NO_TRANSLATOR=1 (the translator never opened: airsweep.c, round 29) over the
#       files, restarted after the file a crash was in (its functions are then counted as crashes); every function's
#       NTX line to OUT.tsv, then the table. The environment passes through (AIRSWEEP_PLUGIN_FC=1 for the plugin's
#       request of a function made without constants).
#   independence.py log DRIVER.log...
#       a development plugin's log with NVMTL_AIR_NIR_NO_TRANSLATOR=1 (plugin/nvmtl_no_translator.h): the functions it
#       made or tried (NTX-FUNCTION lines) and every blocked entry (NO-TRANSLATOR lines), counted the same way. Round 31:
#       a log of the production path (the switch off) the same way: each entry into the translator a development plugin
#       actually called, once per function and entry (TRANSLATOR-CALL lines, the xl_* wrappers of NVMTLLibraryLoad.m),
#       the entry "load" naming the function the translator's library was first opened for. A function counts as made
#       with no translator call only when no such line names it.
#   independence.py table OUT.tsv...
#       the table of sweeps already run (their OUT.tsv).
#   --json FILE (before the mode): the counts as JSON too.
#
# A function is made with no translator call when no entry into the translator was needed for it: in a sweep, the
# frontend made and reflected it on the first request ("none"); in a log, no NO-TRANSLATOR line names it. The rest are
# grouped by the entry they needed (the first, in a sweep the only one), with the reasons folded (numbers to N,
# parentheses to (..)). A function a sweep finds naming visible functions or a table ("deferred-link": the plugin makes it
# at its pipeline's link, from a linked text a sweep does not have) is said apart and not counted. The entry "load" (the translator's library opened for the cache tag) is process-wide: said, not
# counted against a function. Round 30: the translator's library is opened lazily (only for the SPIR-V road), and with
# the switch never: a "load" line names the place in the plugin that asked for it; the table's process-wide line says
# whether the library was opened at all (a log: "translate: opened"; a sweep never opens it).
import collections, json, os, re, subprocess, sys, tempfile


def fold(m):
    m = re.sub(r"\(.*?\)", "(..)", m)
    m = re.sub(r"\b(air|llvm)\.([a-z_0-9]+(?:\.[a-z_0-9]+)*?)(\.(?:[usf]\.)?v?\d*[if]\d+)+\b", r"\1.\2", m)
    m = re.sub(r"0x[0-9a-f]+", "0xN", m)
    m = re.sub(r"\b\d+\b", "N", m)
    return m[:150]


class Count:
    def __init__(self, name):
        self.name = name
        self.functions = {}            # (stage, name), or (file, name, stage, constants) -> set of entries
        self.why = collections.defaultdict(collections.Counter)   # entry -> folded reason -> functions
        self.names = collections.defaultdict(set)                 # entry -> function names
        self.crashes = 0
        self.process = collections.Counter()
        self.opened = None             # round 30: the translator's library opened in the process (a log), None: a sweep

    def add(self, key, entry, why):
        s = self.functions.setdefault(key, set())
        if entry and entry != "none":
            if entry not in s:
                self.why[entry][fold(why)] += 1
                self.names[entry].add(key[1])
            s.add(entry)

    def summary(self):
        # a function a sweep cannot judge (deferred to its pipeline's link) is said apart, not counted either way
        deferred = sum(1 for e in self.functions.values() if e == {"deferred-link"})
        n = len(self.functions) - deferred
        free = sum(1 for e in self.functions.values() if not e)
        by = collections.Counter()
        first = collections.Counter()
        for e in self.functions.values():
            if e == {"deferred-link"}:
                continue
            for x in e:
                by[x] += 1
            if e:
                first[" + ".join(sorted(e))] += 1
        return {"set": self.name, "functions": n, "no_translator_call": free,
                "percent": round(100.0 * free / n, 2) if n else 0.0, "by_entry": dict(by), "by_entries": dict(first),
                "crashes": self.crashes, "process": dict(self.process), "deferred_link": deferred,
                "library_opened": self.opened,
                "deferred_names": sorted({k[1] for k, e in self.functions.items() if e == {"deferred-link"}})[:40],
                "reasons": {k: dict(v.most_common(12)) for k, v in self.why.items()},
                "names": {k: sorted(v)[:40] for k, v in self.names.items()}}

    def show(self):
        s = self.summary()
        print("== %s: functions %d, made with no translator call %d (%.2f%%)%s" %
              (s["set"], s["functions"], s["no_translator_call"], s["percent"],
               ", crashes %d (not counted)" % s["crashes"] if s["crashes"] else ""))
        if s["deferred_link"]:
            print("   deferred to a pipeline's link (a sweep has no linked text; not counted): %d (%s)" %
                  (s["deferred_link"], ", ".join(s["deferred_names"])))
        print("   process-wide: the translator's library opened: %s" %
              ("no (a sweep never opens it)" if s["library_opened"] is None else "yes" if s["library_opened"] else "no"))
        for k, v in sorted(s["process"].items()):
            print("   process-wide (not a function's): %s x%d" % (k, v))
        for e, c in sorted(s["by_entry"].items(), key=lambda x: -x[1]):
            print("   %6d  %s" % (c, e))
            for r, rc in sorted(s["reasons"].get(e, {}).items(), key=lambda x: -x[1])[:8]:
                print("          %5d  %s" % (rc, r))
            names = s["names"].get(e, [])
            if len(names) <= 12:
                print("          names: %s" % ", ".join(names))
        if len(s["by_entries"]) > 1 or any(" + " in k for k in s["by_entries"]):
            print("   by the set of entries a function needed:")
            for k, v in sorted(s["by_entries"].items(), key=lambda x: -x[1]):
                print("   %6d  %s" % (v, k))
        return s


def run_sweep(exe, nvk, llvm, out, files, name):
    env = dict(os.environ, MESA_SHADER_CACHE_DISABLE="true", AIRSWEEP_NO_TRANSLATOR="1")
    c = Count(name)
    o = open(out, "w")
    while files:
        with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as t:
            t.write("\n".join(files) + "\n")
            lst = t.name
        p = subprocess.Popen([exe, "--reflect", nvk, llvm, "-", lst], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                             text=True, env=env, errors="replace")
        current = None
        for line in p.stdout:
            f = line.rstrip("\n").split("\t")
            if f[0] == "BEGIN":
                current = f[1]
                continue
            if f[0] == "NTX" and len(f) >= 6:
                o.write(line if line.endswith("\n") else line + "\n")
                c.add((f[1], f[2], f[3], f[6] if len(f) > 6 else "-"), f[4], f[5])
        rc = p.wait()
        os.unlink(lst)
        if rc == 0:
            break
        # the process died in the file it last began: its functions not counted, the sweep goes on after it
        o.write("CRASH\t%s\trc %d\n" % (current, rc))
        c.crashes += 1
        at = next((i for i, l in enumerate(files) if l.split("\t")[0] == current), None)
        files = files[at + 1:] if at is not None else []
    o.close()
    return c


def read_tsv(path, name):
    c = Count(name)
    for line in open(path, errors="replace"):
        f = line.rstrip("\n").split("\t")
        if f[0] == "NTX" and len(f) >= 6:
            c.add((f[1], f[2], f[3], f[6] if len(f) > 6 else "-"), f[4], f[5])
        elif f[0] == "CRASH":
            c.crashes += 1
    return c


def read_log(paths, name):
    c = Count(name)
    c.opened = False
    for path in paths:
        for line in open(path, errors="replace"):
            if "NVMTL: translate: opened " in line:
                c.opened = True
            i = line.find("NTX-FUNCTION\t")
            if i >= 0:
                f = line[i:].rstrip("\n").split("\t")
                if len(f) >= 3:
                    c.add((f[1], f[2]), None, "")
                continue
            i = line.find("NO-TRANSLATOR\t")
            if i < 0:
                i = line.find("TRANSLATOR-CALL\t")   # round 31: the production path's calls
            if i < 0:
                continue
            f = line[i:].rstrip("\n").split("\t")
            if len(f) < 5:
                continue
            entry, stage, fn, why = f[1], f[2], f[3], "\t".join(f[4:])
            if fn in ("-", "", "?") and entry != "load":
                c.process["%s: no function named (%s)" % (entry, fold(why))] += 1
                continue
            if entry == "load" and fn in ("-", ""):
                # round 30: the place that asked for the library (named in the reason), not folded away
                m = re.search(r"asked for by (\S+)", why)
                c.process["load: asked for by %s" % m.group(1) if m else "load: " + fold(why)] += 1
                continue
            c.add((stage, fn), entry, why)
    return c


def main(argv):
    out_json = None
    if argv and argv[0] == "--json":
        out_json, argv = argv[1], argv[2:]
    if not argv:
        print(__doc__ if __doc__ else open(__file__).read().split("\nimport")[0])
        return 2
    mode, args = argv[0], argv[1:]
    sets = []
    if mode == "sweep":
        exe, nvk, llvm, out = args[:4]
        files = []
        for a in args[4:]:
            files += [l.rstrip("\n") for l in open(a[1:]) if l.strip()] if a.startswith("@") else [a]
        sets.append(run_sweep(exe, nvk, llvm, out, files, os.path.basename(out)))
    elif mode == "log":
        sets.append(read_log(args, " ".join(os.path.basename(os.path.dirname(a)) or a for a in args)))
    elif mode == "table":
        sets += [read_tsv(a, os.path.basename(a)) for a in args]
    else:
        print("independence.py: mode is sweep, log or table")
        return 2
    res = [s.show() for s in sets]
    if out_json:
        json.dump(res, open(out_json, "w"), indent=1, sort_keys=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
