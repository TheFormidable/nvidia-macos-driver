# Round 30 progress (restart point)

Brief: w40/instructions.txt. Branch claude/project-thread-gxf7qa, src at 04066b7d at start. caffeinate pid in
w40/caffeinate.pid. Counters 0/0/0/0 at start; bootargs as round 29.

## Part 1: no doubt left to ask (done, not committed yet)
- ABI 16 (nvk/air/nvmtl_air_nir_abi.h, copied to plugin/): request.flags2 (REQUEST_V16_SIZE 336) with
  NVMTL_AIR_NIR2_OWN_DOUBTS; result.descriptor_own (was `reserved`), result.descriptor_kept8 (was `reserved_v11`), both
  inside the cached result (no cache-entry change); NVMTL_AIR_NIR_RES_ADDRESSES (1<<7) on a refusal.
- Frontend (air_to_nir.c): air_ssbo_doubt with own_doubts: 64-bit load / store into a doubtful kept buffer -> the
  frontend's own form (desc_bits MIXED: each access as itself, checked whole; stores at wide offsets guarded as the raw
  form guards them; loads unguarded), own_kept8 for 64-bit accesses; a pointer used as a value -> RES_ADDRESSES refusal.
  Argument-buffer arrays indexed with data counted as candidates under own_doubts (they were missed: the sweep's UNASKED
  on r_k30_argbuf) and kept by the same analysis. A select or a phi of pointers into several kept buffers: the
  descriptor chosen with the offset (air_val.ddesc/dmask, air_phi.dvar), as the translator's module joins its two storage
  buffers (r_k30_choice showed the translator keeps both: KBUG with the address rule).
- Plugin: flags2 set with KEPT_SELF and a v16 NVK; RES_ADDRESSES -> nvmtl_air_nir_no_oracle_retry with no translator
  (pipeline path and the reflection path at newFunctionWithName:); descriptor_kept8 -> kept8; with v16 the descriptor
  retry never asks the translator. Log lines say the own form and its reason.
- Cards r_k30_wide, r_k30_store, r_k30_choice, r_k30_argbuf (r_k30.metal, render_tests.h): both roads pass, att0 bytes
  equal; before (w40/nvk-0 = w39/nvk-6, w39/plugin-dev-4, NTX=1): wide/store/choice FAIL (no function: the translator
  asked), argbuf passes but was read at its address where the translator keeps it (UNASKED). r_kept, r_kept_mixed,
  r_kept_guarded, r_k26_release, r_k26_text_release, r_k29_noracle, r_k29_text pass on the road with no translator call.
- airsweep: flags2, ADDR line (production's no-oracle answer; the translator's kept buffers as oracle), KSELF verdict
  FORM (own form); sweep.py: ADDR class, KFORM lines.
- Sweeps p1 (nvk-3): cache bugs 0, debt 22 (=), descriptor retries 0 (round 29: 1), textFragment_watchPreview address
  class with its reflection now the frontend's, EQUAL to the translator's; ws 195/16, ws-fc debt 3, ca debt 2 (=).

## Part 2: a process on the road without the translator's library (done)
- NVMTLLibraryLoad.m: nvmtl_cache_tag_modes (shared mode suffixes); gRoadTag (road-<sha256 of plugin uuid, NVK ids,
  LLVM identity, ABI version> + modes; nvmtl_road_tag_set from nvmtl_air_nir_on) for nir1/nrf1 entries
  (nvmtl_roadcache_path_air); gIdxTag (idx-<plugin uuid, air-runtime LLVM, nvmtl-air-dis> + modes) for library-index
  records; nvmtl_index_metallib_uncached without the translator gate; stale sweep per kind (road/translator).
- nvmtl_xlate_ready lazy: logs who first asked (image offset); under NTX never opens (each asker logged as entry load);
  the /Library/GPUBundles/nvmtl fallback only for the installed bundle; absent -> plain notice "the SPIR-V road is
  unavailable in <process> ...".
- nvmtl_vk.c: nvmtl_table_ubo without the translator (it opened it at set-layout creation); nvmtl_uniform_cbuf_on
  without xlate_promote_uniform (the SPIR-V road's try_gl_uniform opens it when it is made); pretranslation off on the road.
- plugin-run.sh PLUGIN_RUN_NO_TRANSLATOR_LIB=1; plugin_run prints "translator library: loaded|not loaded".
  w40/abyss-run.sh ABYSS_NO_TRANSLATOR_LIB=1.
- Results (nvk-3, plugin-dev-4): plugin set on the road without the library 238 pass / 0 fail / 10 skipped, "translator
  library: not loaded" (only the 4 by-design refusals asked for it); NVMTL_AIR_NIR=0 with the copy: 233 fail with
  "the AIR->SPIR-V translator is not loaded", one plain notice, no crash, counters 0; MetalAbyss (w40/abyss-runs/notr)
  rc 0, 64 PASS lines, no open attempt.

## Part 3: what cleans
- T&: packed structures in air_k23_type_ok: debug_color_line_vert b1 closed (SAME). Left: custom_mesh_vert b1,
  pbr_vertex b1, particle b1, primitive_image b4 (the k23 rule is not reached for them).
- Phis: normalize_switch_bypass_merges ported as far as it decides whether it rewrites (air_k16_bypass_rewrites): no
  rewrite in the 13 bypass functions, so they now stop at "a loop with two latches" (13); "not one ret, or the plan
  budget" (9). An actual rewrite stays refused (renumbering not ported; none met).
- Unbound 2: not closed.
- NVK w40/nvk-5 = everything so far; plugin w40/plugin-dev-5.

## Part 4: the measure (done; NVK w40/nvk-5, plugin w40/plugin-dev-6)
- NTX now also keeps the translator's library closed: nvmtl_xlate_ready logs each asker as entry load, attributed to the
  function in the NTX context (newFunctionWithName:) or process-wide; independence.py prints "process-wide: the
  translator's library opened: yes/no".
- plugin set (w40/ntx-after2): 284 functions, 280 with no translator call; the 4 left are the by-design refusals of both
  roads (ib_refuse spirv; mad_sat_v, tex_pixborder, tex_depth_asize load); library not loaded. rt 8/8, tg 4/4.
  MetalAbyss (w40/abyss-runs/ntx-after) 85/85, PASS 63, UNSUPPORTED 2, library not opened.
- sweeps (logs/r30/ntx-*-after): cache plugin form 10,799/10,799 (13 deferred-link, 2 crash files), wsp 211, wsfc 26,
  ca 192, desk 456, fcp 4,742/4,742.
- Every set (fcp inside the cache): 12,061 of 12,061 = 100 % without the 4 by-design (12,061/12,065 = 99.97 % with them).
  Round 29's end: 12,049/12,060 = 99.91 % (12,049/12,056 = 99.94 % without the by-design 4).
- Host tests: test_air_nir_plugin 90 ok (new check: road without the translator), refusal 5 arms, registry selftest
  41/41, check 0 problems, test_no_translator ok.
- Code commit 629e78aa (not pushed yet). After it: the stale sweep in a road process also sweeps the translator's
  entries of another build (named by its file), plugin w40/plugin-dev-7 (to be tested with w40/stale-test).

## The end
- Full set (w40/cp, logs/r30/cp-end.log): road 238/10 skipped, SPIR-V 237/11, exp 236/12, robust 122/2 both, dumps 96
  equal, fetch modes the same bytes, WS marker trio, fetch-direct, shared events, debug layer 9/9 + vft 0 messages, no
  SPIR-V 31/31 (r_kept* and r_k30 among them), mipmaps, ntx-a8 2/2, no translator library on the road 238 (not loaded),
  safe start with it 233 refused plainly (1 notice, no crash), MetalAbyss without it rc 0 / 64 PASS lines, rt 46/46 and
  tg 9/9 both equal, reflection card as round 29. Stale sweep (w40/stale-test, plugin-dev-7): road and translator
  entries of other builds dropped, library not loaded. Counters 0/0/0/0 throughout.
- End sweeps (logs/r30/*-end.*): bugs 0, reflections different 0; cache equal 5,960 / refused 4,852 (textFragment_watchPreview
  now made: address class); fcp 4,742 equal; debt 34 -> 33 buffers (phis 22, T& 9, unbound 2), 32 -> 31 functions; wsp 3.
- Commits 629e78aa (code), 5dbb662b (stale sweep in a road process), then docs.

## Package 3.0.53 (not installed)
- w36/package.sh 3.0.53 at 707569f1 (logs/r27/package-3.0.53-build.log, rc 0): NVK, plugin (release, warnings 0) and
  translator rebuilt; VERSION 3.0.53, NULLMOTH-LOCAL-BUILD.txt commit 707569f1.
- w36/sign.sh 3.0.53 w40/signed: nullmoth-nvidia-3.0.53-air2nir.tar.gz, sha256
  0fdb4f6ba971eecb5b17b7b0ce5a24d53c86dfc0a2fbfcf27ae4d3ce6dfe5b1c, 417,434,944 bytes; check_package: SHA256SUMS lists
  all 587 files, no problem; chain NullMoth Fork Software Signing / Code Signing CA / Root CA as 3.0.52. The translator
  stays in the package (the oracle and the safe start). First start after install is cold (the new road and index tags).

## NEXT
- Phis 22: a loop with two latches (13) and "not one ret, or the plan budget" (9): the planner port's next constructs;
  an actual switch bypass rewrite needs the layout renumbering (none met).
- T& left: custom_mesh_vert b1, pbr_vertex b1, particle b1, primitive_image b4 (the k23 rule is not reached for them),
  and the CA/WS-fc phi-indexed T& buffers.
- Unbound 2 (particle_mesh_vert b3/b13): the translator's folding of the helper that reads them.
- Carried: the checked limit on a kept buffer's base address (Isaac, 2026-12-01).
