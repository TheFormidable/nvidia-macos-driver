# Round 31 progress (restart point)

Brief: w41/instructions.txt. Branch claude/project-thread-gxf7qa, src at 37abe2c1 (72c02f04 + the cloud's docs commit)
at start. caffeinate pid in w41/caffeinate.pid (restart it after a reboot). Counters 0/0/0/0. The Mac was shut down at
03:46 local (08:46Z) mid-round and booted again at 12:20 local (17:20Z); 3.0.53 still installed (boot checked, reported).

## Part 1: what breaks
- Reproduced as a normal process on 3.0.53's tree (w41/tree-3053 = worktree at 3465b7cd, plugin w41/plugin-3053, NVK
  w40/nvk-5 = 3.0.53's frontend): card r_k31_link (r_k31.metal + r_k31_fx.metal, -fno-strict-aliasing), road on, no
  switch, cold, library present and unopened -> SIGSEGV at 0x0, stack nvmtl_link_stage -> nvmtl_air_nir_lazy ->
  nvmtl_air_nir_function_reflection -> nvmtl_translator_reflection -> nvmtl_reflect_air_cached -> 0x0 (as SecurityAgent),
  w41/runs/crash-3053b.log, ~/Library/Logs/DiagnosticReports/plugin_run-2026-12-02-033900.ips.
- With 72c02f0 (w41/plugin-72c): no crash; the translator's reflection is opened and used (w41/runs/fix-72c).
- Found on the way (both FIXING):
  a) r_k31_link draws WRONG on the road (pixel 0: 0 vs 0.76; SPIR-V road passes): the frontend's round-15 store of an
     argument texture into a local object stores 0, and a pointer load of that field at a run-time index reads that 0 as
     an argument-buffer handle word (air_is_handle) -> heap slot 0. Silent wrong result = a bug.
  b) r_k31_linkmd (the effect with !tbaa): the C link appends the effect's body with its own module's metadata numbers ->
     "use of undefined metadata '!26'" (LLVM's parser) -> SPIR-V road; a number that exists names another node (wrong
     !range/!tbaa for LLVM's passes). Only six attachment kinds in the cache (tbaa, noalias, alias.scope, tbaa.struct,
     range, llvm.loop) + llvm.experimental.noalias.scope.decl(metadata !N) calls.
- Audit (25 call sites read): guarded already except nvmtl_link_dylibs (xlate_link_ext with no nvmtl_xlate_ready: a cold
  process refuses a dylib link as "no nvmtl_link_externs"), nvmtl_function_reflection (opens the library before it checks
  for AIR: iconservicesagent), nvmtl_reflect_air_cached (cache key and tag made before the library is opened: "untagged"
  -> no cache file), xlate_free assumed with xlate.

## Done since (code commit 16adef35, pushed)
- Audit list: `python3 src/tools/check_xlate_guards.py` prints every site (48 call sites, 20 entry points wrapped,
  2 never called: xlate_vrefs, xlate_lower_mesh); every call is an xl_* wrapper's (NVMTLLibraryLoad.m block "every call
  into the translator's library"): nvmtl_xlate_ready_at + pointer test, plain refusal ("the translator's library is not
  available in this process (<entry point>)"). Fixed besides: nvmtl_link_dylibs (cold refusal), nvmtl_function_reflection
  order, nvmtl_reflect_air_cached key, ready requires nvmtl_translate_free. Checker shown to fail on a raw call and on a
  wrapper without its gate. Host tests (w41/host-tests.sh p1): plugin 90 ok (94 with the two new checks), refusal 5 arms,
  registry 41/41 and 0 problems, test_no_translator, test_link_hints ok. Release plugin builds with 0 warnings.
- Frontend (nvk-3 = out/nvk-build now): local handle forwarding/choice (air_local_handle_load), unspliced linked helper
  reflection decided by the frontend (RES_REFLECT_ACCESS never set). A broader kept rule for the text inliner was tried
  and reverted (no effect with constants; see below).
- Plugin: link hints dropped (nvmtl_link_hints.h), TRANSLATOR-CALL measure lines (dev), NTX-FUNCTION always (dev).
- Cards: r_k31_link, r_k31_linkmd, r_k31_choice (render), k31_vft (compute VFT): after pass on both roads, dumps equal
  (w41/runs/k31-nir, k31-spv); before (w41/plugin-before = 3.0.53 behaviour + measure hooks, NVK w40/nvk-5): all 4 FAIL
  (wrong values or the SPIR-V road) with the translator's reflection asked; 3.0.53's plugin crashes on r_k31_link.

## The honest measure (production path, no switch)
- Plugin set (w41/measure-plugin.sh; w41/m-before, w41/m-after1): before 280/288 functions with no translator call
  (4 by design + the 4 new cards' functions), after 284/288 (the 4 by-design refusals: ib_refuse spirv, mad_sat_v,
  tex_pixborder, tex_depth_asize); rt 8/8, tg 4/4 both. The library is still opened in that process (by the by-design 4).
- Linked set on the system's own libraries (w41/linkm-3.txt, plugin_run PLUGIN_RUN_LINKM, one process per line;
  w41/linkm-table.sh): RenderBox custom_effect/primitive/filter/accumulator + uber_fragment, MPSImage
  reduce_statistics_intermediate, effects lm_rb_dead/layer/args, lm_cc_dead/args, without and with constants (0=all
  ones): 32 links. 3.0.53: 8 of 32 crash (every layer effect on the 4 custom fragments, both constant forms).
  Before (plugin-before): 21 none, 8 the translator's reflection, 3 SPIR-V (an effect reads a texture its entry's
  constants leave out: constants off only); the handle-word reads wrong and unseen. After: 28 none, 4 SPIR-V (that
  constants-off class, refused by design). With constants (15 links): 11 -> 15.
- The cache's 13 deferred-link functions linked as the plugin links them (tools/air-nir/linkset.c, w41/linkset, two
  effects each: dead, local) = 26 linked texts: before 17/26 (9 REFLECT_ACCESS), after 26/26 (logs/r31/ntx-linkset-*).
  Oracle (w41/sweep.sh linkset-fc, constants given to RenderBox's): reflection equal 26/26, kept bugs 0, debt 8 functions
  / 10 buffers (frontend keeps, translator not). Without constants (linkset-p2): 1 KBUG + 1 UNASKED, both on a buffer
  whose argument the constants-off form leaves out (the frontend binds nothing, the translator's constant-less module
  keeps it once its text inliner splices the helper); SAME with constants.
- Reflection check in the plugin (NVMTL_AIR_NIR_REFL_CHECK=1, linkm-rcheck2): 28 equal, 4 not compared (refused).

## End (code 77e12317: the LSTM fix after the first end sweep refused 30 MPS LSTM kernels at 16adef35)
- Full set w41/cp2 (logs/r31/cp-end2.log, NVK w41/nvk-6, plugin w41/plugin-dev-3): everything passes (see
  docs/AIR-TO-NIR.md round 31 "Tested"); cold set 1,008 processes 0 crashes; counters 0 throughout.
- Sweeps end2 (logs/r31/*-end2.*): as round 30: bugs 0, reflections different 0, debt 33 buffers by group unchanged.
- Independence (production path + NTX sweeps, logs/r31/ntx-*-final, w41/m-final): every set with the linked functions
  12,119 of 12,123 (99.97 %) without the 4 by design; before 12,099 (99.80 %). MetalAbyss 85/85 before and after.
- IFT link (metal-linkm/lm_ift, w41/runs/ift-*): the translator links it (C link declines) and the frontend refuses the
  linked text: before and after the same (left).
- Debt: not worked on.

## Package 3.0.54 (not installed)
- w36/package.sh 3.0.54 at 394541a6 (logs/r27/package-3.0.54-build.log, rc 0): NVK and the plugin rebuilt (release
  plugin sha 07bc34cc, warnings 0), the translator up to date; VERSION 3.0.54, NULLMOTH-LOCAL-BUILD.txt commit 394541a6.
- w36/sign.sh 3.0.54 w41/signed: nullmoth-nvidia-3.0.54-air2nir.tar.gz, sha256
  233f2b8122c287bfbb9fb7e2b16ab3b830e300f0071caa43f015cd51244dfcd6, 417,430,192 bytes; check_package: SHA256SUMS lists
  all 587 files, no problem; chain NullMoth Fork Software Signing / Code Signing CA / Root CA as 3.0.53. First start
  after install: the road's entries are named by the new build (cold once).
- Scratch worktrees of src: w41/tree-3053 (3465b7cd) and w41/tree-before (37abe2c1 + the measure hooks).

## NEXT (later rounds)
- A table of linked intersection functions (the C link declines ift_runtime's rewrite; the frontend refuses the linked
  text) and dynamic-library externs (nvmtl_link_externs, not ported): the translator's still.
- The debt (33 buffers: phis 22, constant T& 9, unbound 2).
note: the running copy keeps the old line; MetalAbyss production log is out/report.driver.log
