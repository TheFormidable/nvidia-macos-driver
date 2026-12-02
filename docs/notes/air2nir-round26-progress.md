# AIR-to-NIR round 26 progress (w35)

Brief: w35/instructions.txt (coordinator's round 26 from Isaac's 2026-12-01 23:10Z message: production keeps the oracle;
an experimental mode, dev plugins only, makes functions the translator cannot judge; validation without an oracle).
Branch claude/project-thread-gxf7qa, start 8b52c476. caffeinate pid in w35/caffeinate.pid. Counters 0/0/0/0 throughout.

## Done
- ABI version 15 (nvk/air/nvmtl_air_nir_abi.h, copied to plugin/): NVMTL_AIR_NIR_NO_ORACLE (1<<30), NVMTL_AIR_NIR_VALIDATE
  (1<<31), result.no_oracle/no_oracle_size (the JSON report), NVMTL_AIR_NIR_RES_NO_ORACLE (1<<6), RESULT_V14_SIZE 2176.
- Frontend (air_to_nir.c, round-26 block before the exports): air_nc_decide (no-oracle: desc_given, nothing kept), the
  decisions with reasons, nir_validate compiled in at the END of air_to_nir.c (NDEBUG undefined, names renamed, abort ->
  longjmp; unstructured stage: block-order errors only set aside), air_nc_stage after emit/goto_ifs/guard_helpers/
  vars_to_ssa/dce/gl_uniform/final, air_nc_check_nir (recorded accesses: mode vs AIR space, leaf bits/comps, align <= AIR,
  device-address roots, threadgroup/thread offset from a device address, null-test guard info), air_nc_bindings.
  w35/rebuild-lib.sh (logs/r26/rebuild-lib.log), 0 warnings. NVKs: w35/nvk-before.dylib (start), w35/nvk-1.dylib.
- Tools: src/tools/air-nir/no-oracle/{nocheck.c, no_oracle.py, air2ll.c}. nocheck NVK LLVM XLATE LIST OUTDIR (NOCHECK_MODE
  no-oracle|validate|production): frontend + reflection + translator module/lowering/reflection + NVK pipeline with
  CAPTURE_INTERNAL_REPRESENTATIONS (NAK assembly <k>.nak*.txt, NVK NIR <k>.nvknir*.txt). Built: w35/nocheck, w35/air2ll.
  no_oracle.py OUTDIR: checks a-e + class.
- First results (w35/nc1): textFragment_watchPreview (cache dd2479...) and rk26_fs made in no-oracle mode, all checks PASS;
  translator: module made, its LOWERING errs ("logical null buffer pointer requires explicit lowering"); its reflection
  exists and equals the frontend's on every key. Device RTX 5050 (GB207, SM 12.0).
- FINDING: release behaviour today: the road refuses textFragment, the SPIR-V road MAKES it (plugin keeps the translator's
  module as-is when its address lowering refuses; nvmtl_vk.c g0). Round 24's "neither road makes it" was wrong.
- Plugin (NVMTLAirNir.m): nvmtl_air_nir_no_oracle_on (dev only, env NVMTL_AIR_NIR_NO_ORACLE=1, NVK v15),
  nvmtl_air_nir_no_oracle_retry, trigger: no module, or g_nvmtl_lowering_refused (nvmtl_vk.c) and the DESCRIPTORS retry
  refused. Report appended to <spvcache>/air-nir-no-oracle.jsonl. Cache entries keep only RESULT_V14_SIZE bytes
  (nvmtl_air_nir.h NVMTL_AN_RESULT_CACHED): same entry format as 3.0.51. Dev plugin w35/plugin-dev-2.
- Tests: metal-render/r_k26.metal (rk26_vs, rk26_fs, rk26_textvs); render_tests.h r_k26 (needs_env, road, CPU),
  r_k26_release (unless_env, spirv_road, CPU), r_k26_text / r_k26_text_release (the system's textFragment_watchPreview from
  PLUGIN_RUN_EXTRA_AIR=w35/extra/sa_text.metallib = SetupAssistantSupportUI default.metallib copy, NOT in the tree; our
  vertex stage via new rtest.vair; grids that make the null and empty paths -> 0). New rtest fields unless_env, vair.
  Runs (w35/runs): rel/spv: r_k26_release + r_k26_text_release PASS on the SPIR-V road; exp (switch): r_k26 + r_k26_text
  PASS on the road (TIMES=2), log "made WITHOUT AN ORACLE ... validation passed".

## NEXT
- switch registry row (tier: diag like REFL_CHECK; dev closed to new rows), SWITCHES.md via gen.
- airsweep: NOC class in the sweep (sweep.py "no oracle"); calibration nocheck --validate over samples.
- full set (w34/cp-runs.sh adapted), sweeps, docs, CHANGELOG, commit, push. No package.
- Release check: w35/build-plugin-release-local.sh -> w35/plugin-rel-2 (-DNVMTL_RELEASE=1, 0 'WITHOUT AN ORACLE' strings).
  With NVMTL_AIR_NIR_NO_ORACLE=1 it keeps r_k26/r_k26_text on the SPIR-V road (as the installed 3.0.51 plugin+NVK do:
  w35/runs/k26-3051, k26-relplug-d); without it, r_k26_release/r_k26_text_release attachments byte-equal between 3.0.51
  and the tree's release build (w35/runs/k26-3051d vs k26-reld); the experimental road's r_k26 and r_k26_text bytes equal
  3.0.51's SPIR-V road bytes too.
- Registry: env NVMTL_AIR_NIR_NO_ORACLE diag (like REFL_CHECK; dev tier closed to new rows) since 3.0.51 review 3.2;
  SWITCHES.md regenerated; check 0 problems.
- Calibration (w35/cal, run.sh NAME LIST [MODE]; reports *.report.txt): validate mode on cache 140 (100 EQUAL + 40 KSELF,
  seed 26, w35/cal/cache.list), WS 60, desk 60. First runs failed many checks: ALL were the checker's own errors (SSBO
  deref root through casts; reflection kinds StorageImage/ThreadgroupBuffer/ColorInput, access Storage, Sint; fc indices
  by param; vertex node's args are ops[2], ops[3] = air.patch -> TessellationEvaluation; mask direction; nocheck
  robustness + kernel UNCHECKED + TESS flags in the reflect request). After fixes: 259 made, every check PASS (1 WS tile
  function refused as in production). no_oracle.py --selftest w35/nc1: 11/11 corruptions caught.
- Sweep class: w35/airsweep (AIRSWEEP_NO_ORACLE=1) + sweep.py: logs/r26/noc-test*.tsv NOORACLE lines, 2 made, PASS.
- Host tests: test_air_nir_plugin 88 ok (after moving the dev retry before *why so every return -1 sets why last),
  refusal reasons 5 arms, switch registry 0 failed.
- Full set w35/cp-runs.sh (dev plugin w35/plugin-dev-end built BEFORE the *why reorder; behaviour identical), logs/r26/
  cp-end.log: nir-1 225/9 skipped, spv-1 224/10, exp-1 (switch) 225/9: differs from nir-1 only in r_k26 family.
- Docs drafted in w35/docs (section.md, tested.md, changelog.md); inserted in docs/AIR-TO-NIR.md (@@TESTED@@ placeholder
  to fill) and CHANGELOG.md; round 24/25 textFragment lines corrected.

## End (2026-12-01, 19:18-20:20 -05)
- Full set w35/cp-runs.sh (logs/r26/cp-end.log, w35/cp): road 225 pass / 9 skipped, SPIR-V 224 / 10, with the switch
  225 / 9 (only the r_k26 family trades places), robust 118 both, dumps 87 equal, fetch 4/4 each mode same bytes, WS
  marker trio, fetch-direct PASS, shared events PASS, debug layer 9/9 + vft 3/3 both (0 incorrect-binding messages),
  no-SPIR-V 14 pass + the 3 expected r_kept* asks, rt cards 14/14 both (same bytes), reflection card road bindings =
  round 25's, tg cards 5/5 both. Counters 0/0/0/0 throughout; WindowServer no GPU line.
- Sweeps w35/sweeps.sh end (logs/r26/*-end.*): identical to round 25 (bugs 0, DIFF 0, debt 44/3/2/1/6 buffers by list),
  no-oracle class 2 made, all checks passed.
- Final builds: NVK w35/nvk-end.dylib (= out/nvk-build), dev plugin w35/plugin-dev-end2 (final source), release
  w35/plugin-rel-end (sha e7a6a0c6, ignores the switch). Final runs w35/runs/final-*, w35/final-noc*: all pass.
- Commits: 9f5dc9d1 (code), then the docs commit. No package (no release behaviour changes).

## NEXT
- The phi group of the debt (42 + 8), the constant-reference typing (12), the base-address check (carried).
- The experimental mode for other "no oracle" shapes as they appear (only textFragment today); an offline NAK compile
  for other SMs would need NVK's descriptor lowering outside a device (not in the tree).
- The reflection card's uniq -w (BSD uniq has no -w; compare by hand as rounds 25/26 did).
