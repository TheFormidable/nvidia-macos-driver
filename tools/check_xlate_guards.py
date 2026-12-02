#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""check_xlate_guards.py - round 31: no call into the translator's library without the library opened first.

Since round 30 the plugin opens the AIR-to-SPIR-V translator's library lazily, so each of its function pointers
(xlate, xlate_refl, xlate_link, ...) is NULL until nvmtl_xlate_ready() has run in the process. 3.0.53 called
nvmtl_reflect through one before anything had opened the library (SecurityAgent and an XPC service crashed at 0x0).
Round 31 routes every call through one wrapper per entry point (NVMTLLibraryLoad.m, the block "every call into the
translator's library"): each calls nvmtl_xlate_ready_at() and tests its pointer before it calls it, and refuses plainly
without them. This check fails when:
  - a function pointer is called anywhere outside that block (a call that could reach a NULL pointer),
  - a wrapper calls its pointer without nvmtl_xlate_ready_at() and a test of that pointer before the call
    (xl_free: a test of the pointer),
  - a call site names an xl_ wrapper the block does not define,
  - a pointer the library is read into (dlsym) is neither wrapped nor said here to be unused.
It prints every call site (file:line, the enclosing function, the wrapper) - the round's audit list.

    python3 tools/check_xlate_guards.py [plugin-dir]
"""
import os, re, sys

here = os.path.dirname(os.path.abspath(__file__))
pdir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(here, "..", "plugin")
# read into a pointer but never called (kept for older builds' symbols): said, not wrapped
UNUSED = {"xlate_vrefs": "nvmtl_visible_refs (the plugin reads the references itself since round 20)",
          "xlate_lower_mesh": "nvmtl_lower_mesh (nvmtl_lower_mesh2/3 replaced it)"}

files = sorted(f for f in os.listdir(pdir) if f.endswith((".m", ".c", ".h")))
src = {f: open(os.path.join(pdir, f), errors="replace").read() for f in files}
lib = src.get("NVMTLLibraryLoad.m", "")
b0 = lib.find("// ---- round 31: every call into the translator's library")
b1 = lib.find("#undef XL_GATE", b0)
problems = []
if b0 < 0 or b1 < 0:
    print("FAIL: the wrapper block is not in NVMTLLibraryLoad.m - the check cannot run")
    sys.exit(2)
block = lib[b0:b1]

# the pointers the library is read into
pointers = sorted(set(re.findall(r"\b(xlate(?:_[a-z0-9_]+)?)\s*=\s*\([a-z0-9_]+\)\s*dlsym\(", lib)))
if "xlate" not in pointers:
    problems.append("no dlsym of nvmtl_translate found (the pattern changed?)")

# 1) no call through a pointer outside the block
raw_call = re.compile(r"\b(xlate(?:_[a-z0-9_]+)?)\s*\(")
for f, s in src.items():
    for m in raw_call.finditer(s):
        if f == "NVMTLLibraryLoad.m" and b0 <= m.start() < b1:
            continue
        line = s.count("\n", 0, m.start()) + 1
        text = s[s.rfind("\n", 0, m.start()) + 1:s.find("\n", m.start())].strip()
        if text.startswith("typedef") or "(*" in text[:text.find(m.group(1)) + 2]:
            continue
        problems.append("%s:%d calls %s outside the wrappers: %s" % (f, line, m.group(1), text[:120]))

# 2) each wrapper: ready and a test of its pointer before the call
wrappers = {}
for m in re.finditer(r"static\s+(?:int|void|uint32_t)\s+(xl_[a-z0-9_]+)\s*\(", block):
    name = m.group(1)
    if name == "xl_unavailable":   # the refusal itself, not a wrapper
        continue
    body_start = block.find("{", m.end())
    depth, i = 0, body_start
    while i < len(block):
        if block[i] == "{":
            depth += 1
        elif block[i] == "}":
            depth -= 1
            if not depth:
                break
        i += 1
    body = block[body_start:i + 1]
    called = raw_call.findall(body)
    if len(set(called)) != 1:
        problems.append("wrapper %s calls %s (one pointer expected)" % (name, ", ".join(sorted(set(called))) or "nothing"))
        continue
    ptr = called[0]
    wrappers[name] = ptr
    at = raw_call.search(body).start()
    before = body[:at]
    gate = re.search(r"XL_GATE\(\s*%s\s*," % re.escape(ptr), before)
    ready = gate or "nvmtl_xlate_ready_at(" in before
    tested = gate or re.search(r"!\s*%s\b|\b%s\s*&&|&&\s*%s\b|\(\s*%s\s*\)" % ((re.escape(ptr),) * 4), before)
    if name != "xl_free" and not ready:
        problems.append("wrapper %s calls %s without nvmtl_xlate_ready_at() first" % (name, ptr))
    if not tested:
        problems.append("wrapper %s calls %s without testing it first" % (name, ptr))
if "XL_GATE" in block and not re.search(r"#define XL_GATE\(ptr, point, e, elen\) do \{ if \(!nvmtl_xlate_ready_at\(XL_SITE\) \|\| !\(ptr\)\) return", block):
    problems.append("XL_GATE no longer opens the library and tests the pointer")

for p in pointers:
    if p not in wrappers.values() and p not in UNUSED:
        problems.append("%s is read from the library but has no wrapper (and is not listed as unused)" % p)

# 3) the call sites
site_re = re.compile(r"\b(xl_[a-z0-9_]+)\s*\(")
func_re = re.compile(r"^(?:static\s+|__attribute__\(\(noinline\)\)\s+)*[A-Za-z_][\w \*<>]*?\b([A-Za-z_]\w*)\s*\([^;]*$|^[-+]\s*\([^)]*\)\s*([A-Za-z_]\w*)", re.M)
sites = []
for f, s in src.items():
    for m in site_re.finditer(s):
        if f == "NVMTLLibraryLoad.m" and b0 <= m.start() < b1:
            continue
        name = m.group(1)
        if name in ("xl_unavailable",):
            continue
        line_start = s.rfind("\n", 0, m.start()) + 1
        text = s[line_start:s.find("\n", m.start())]
        if re.match(r"\s*static\s+(int|void|uint32_t)\s+xl_", text):   # a declaration (NVMTLLibraryLoad.h)
            continue
        if name not in wrappers:
            problems.append("%s:%d calls %s, which is not a wrapper" % (f, s.count("\n", 0, m.start()) + 1, name))
            continue
        fn = None
        for fm in func_re.finditer(s, 0, line_start):
            fn = fm.group(1) or fm.group(2)
        sites.append((f, s.count("\n", 0, m.start()) + 1, fn or "?", name, wrappers[name]))

print("translator entry points read: %d; wrapped: %d; unused: %d; call sites: %d" %
      (len(pointers), len(set(wrappers.values())), len([p for p in pointers if p in UNUSED]), len(sites)))
for f, l, fn, w, p in sites:
    print("  %s:%d  %s  -> %s (%s)" % (f, l, fn, w, p))
for p in sorted(UNUSED):
    if p in pointers:
        print("  unused: %s - %s" % (p, UNUSED[p]))
for p in problems:
    print("FAIL: " + p)
sys.exit(1 if problems else 0)
