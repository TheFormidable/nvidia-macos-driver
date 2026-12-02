# Round 29 progress (restart point)

Brief: w39/instructions.txt. Branch claude/project-thread-gxf7qa, src at 0936557e at start.
Coordinator relay 2026-12-02 04:40Z: Isaac chose "Pasarla a producción" for textFragment(_watchPreview) (part 4: ONE
separate commit, last).

## Done
- Part 0: counters 0/0/0/0, bootargs as round 28 (keepsyms=1 nvfb=1 nvaccel=1 nvfbheads=4 -nvkmsnosmooth -amfipassbeta
  ipc_control_port_options=0 revpatch=sbvmm,cpuname nvfbhidpi=1), caffeinate pid in w39/caffeinate.pid.

## NEXT
- Part 1: the switch NVMTL_AIR_NIR_NO_TRANSLATOR and the measure.

## Part 1: the measure (switch NVMTL_AIR_NIR_NO_TRANSLATOR, diag, development plugins only)
- Plugin: plugin/nvmtl_no_translator.h (pure: entries, once-per-function set, line); gates in NVMTLLibraryLoad.m
  (nvmtl_compile_library_entry, nvmtl_translate_with_fc(_cached), nvmtl_translate_link_cached, variants, sampler/A8/amp
  variants, stage-in, reflection (nvmtl_reflect_air(_cached)), tile rewrite, links (refs, tables, dylib externs)),
  NVMTLDevice.m (mesh lowering), nvmtl_vk.c (address lowering, GL uniform promotion), NVMTLAirNir.m (descriptor retry,
  nvmtl_function_spirv, the reasons of newFunctionWithName: refusals). Log lines "NO-TRANSLATOR<TAB>entry<TAB>stage<TAB>
  function<TAB>why" and "NTX-FUNCTION<TAB>stage<TAB>name" via nvlog_every (nvlog's repeat limiter dropped them at first).
  Pretranslation and the SPIR-V fc warm-up are off with it. Release build: 0 strings (w39/plugin-rel-1).
- Sweeps: airsweep AIRSWEEP_NO_TRANSLATOR=1 (translator never opened; NTX lines: none, deferred-link, descriptor-retry,
  reflection, spirv); tools/air-nir/independence.py (sweep | log | table). w39/ntx-sweeps.sh, w39/ntx-plugin.sh,
  w39/abyss-run.sh (MetalAbyss copy in w39/abyss with METALABYSS_PLUGIN loading the dev plugin as plugin_run does).
- BEFORE (round 28's code: NVK w39/nvk-0 = w38/nvk-9, plugin w39/plugin-dev-1 = 3.0.52's source + the gates):
  | set | functions | no translator call | % | the rest, by entry |
  | plugin set (plugin_run, 241 tests) | 279 | 266 | 95.34 | spirv 13: refused by both roads by design 4 (ib_refuse, mad_sat_v, tex_pixborder, tex_depth_asize); a kept buffer in doubt with a pointer used as a value or a 64-bit/store access, so newFunctionWithName: makes it with the translator 7 (rk29_vs, rk29ab_vs = new cards; rk26_fs, textFragment_watchPreview = no oracle; rk_fs, rkm_fs, rkg_fs = r_kept*); the A8-target variant made before the road (ra8_fs) 1; fragment [[primitive_id]] (rq_fs) 1 |
  | rt cards | 7 | 5 | 71.43 | spirv 2: intersection queries (rq_prim, rq_inst: "the structure parameter is also used as ordinary memory") |
  | tg cards | 4 | 4 | 100 | - |
  | MetalAbyss (tests, micro quick, compile, scene light) | 85 | 85 | 100 | - (PASS 63 FAIL 0, 2 unsupported features) |
  | AIR cache, plugin form (made without constants) | 10,800 | 10,797 | 99.97 | descriptor-retry 3 (custom_mesh_vert, textFragment, textFragment_watchPreview); 13 deferred to a link (RenderBox custom fragments, uber_fragment, k, reduce_statistics_intermediate: not counted); 1 file timed out (60 s alarm, the same MPS module as round 28's crash) |
  | WindowServer, plugin form | 211 | 211 | 100 | - |
  | WindowServer constant variants | 26 | 26 | 100 | - |
  | CoreAnimation records | 192 | 192 | 100 | - |
  | desktop records | 456 | 456 | 100 | - |
  | made without constants (fcp list, subset of the cache) | 4,742 | 4,740 | 99.96 | descriptor-retry 2 (custom_mesh_vert, textFragment) |
  Every set together (fcp inside the cache): 12,060 functions, 12,042 with no translator call: 99.85 %.
  Process-wide in every process: the translator's library is opened (its build names the cache tag of the SPIR-V, NIR
  and library-index entries; nvmtl_index_metallib requires it): not a function's, said once ("load").
  Logs: logs/r29/ntx-*-before.*, w39/ntx-before/*.txt, w39/abyss-runs/ntx-before (abyss.json). Counters 0/0/0/0.

## Part 2 and 3 (code commit e6944ae5, pushed)
- custom_mesh_vert: its buffer 5 (optional colors) tested against null (icmp eq ptr %16, null): the translator folds an
  entry parameter's null test to false (native/emitter/functions.rs: pointer parameters of an entry not null), so its
  kept_roots never sees it. Frontend: a null test of an AIR_SSBO pointer = its table address (+ offset) against 0 (as a
  table pointer's test). And its gated [[buffer(14)]] (use_api_v1 from !is_function_constant_defined) made without
  constants: air_k18_gate now falls back to air_tx_gate_unspecialized (round 28's rule for reflections). Result: made
  by the frontend's own analysis, kept 0x32 vs the translator's 0x30 (debt: buffer 1, a packed `constant T&`
  view_constants beside an argument buffer the port does not cover). Plugin note: an unbound buffer slot holds the sink
  buffer's address (never 0), so "unbound" is not null on either road (the r_k29_null_off card was dropped for that).
- The A8-target variant (nvmtl_translate_samplers before the road) moved to the SPIR-V road's path (NVMTLDevice.m).
- Fragment [[primitive_id]]: SYSTEM_VALUE_PRIMITIVE_ID, flat (the translator's input is Flat; NVK's
  nir_lower_sysvals_to_varyings keeps the variable's interpolation; smooth read 0).
- Intersection queries: air_rt_query (allocate/deallocate/reset/next/abort/commit triangle/commit box/getters, side
  table at slot 31), air_rq_reset_use for the structure argument. rt cards 46/46 both roads, outputs equal (w39/rt/q-after).
- Cards before (nvk-0 + plugin-dev-1) / after (nvk-3 + plugin-dev-2): r_k29_null, r_k29_null_ab, r_k29_primid FAIL
  before (SPIR-V road), PASS after with no SPIR-V made; r_k29_a8 (NVMTL_AIR_NIR_NO_TRANSLATOR=1) FAIL before, PASS after;
  rt r_k29-q* 5 FAIL before (SPIR-V road), PASS after; r_primid on both roads now (w39/cards/*).
- Part 3 T&: air_k23_walk reads whole vector/struct/array loads of the type the pointer points at; air_k23_no_rta now
  also judges sized/constant buffers (nunsure). Closed: variable_blur_frag_lph/lpf b1, vfx_post_process b0 (SAME as the
  translator). Left: debug_color_line_vert b1 and custom_mesh_vert b1 (a packed struct: "a GEP of a type not ported"),
  pbr_vertex b1, particle b1, primitive_image b4, fixed_frag_* b7 (not k23 candidates: first index walked / bad use).
- Part 3 phis (22): not closed. normalize_switch_bypass_merges (blocks.rs:1822-2060) inserts a synthetic block after
  each bypass predecessor in the LAYOUT order, and the planner port numbers source nodes by layout (node index ==
  layout position for every rule after it: air_k16_switch_merge's candidates c in s+1..src); the port needs a
  renumbering of the graph first. Unbound 2 (particle b3/b13 no-root): not closed (the translator's module has no
  StorageBuffer for them; its folding of the helper's reads is not the k18 view's).

## Part 4 (textFragment in production; Isaac chose it 2026-12-02 04:40Z) - coded, NOT yet committed (it goes last)
- NVK: NVMTL_AIR_NIR_NO_ORACLE alone = production's run-time checks (the access checker + the bindings the NIR reads
  held to the ABI: air_nc_binding_check, own set 640/641/n<32 kept/32+n/160+n/480+n, heap set 2 bindings 0-4, fetch set
  3 192+n); nir_validate after each stage only with NVMTL_AIR_NIR_VALIDATE (development). A failed check refuses.
  First version wrongly allowed texture/sampler bindings only without the heap: textFragment read 32, 33, 160 -> fixed.
- Plugin: nvmtl_air_nir_no_oracle_retry in every build when g_air_nir_v15 (no module, or the lowering refused it);
  the dev switch NVMTL_AIR_NIR_NO_ORACLE=1 adds VALIDATE + the jsonl report; production logs once per function
  (nvlog_notice: "AIR to NIR made <stage> <f> without an oracle in <process>: ... checks passed").
- Tools: airsweep's NOC class and nocheck's no-oracle mode pass NO_ORACLE|VALIDATE (full validation kept).
- Cards: r_k29_noracle, r_k29_text (road, variant_log "without an oracle"); r_k26_release and r_k26_text_release now
  expect the road. Before (nvk-5 + plugin-dev-3): the 4 FAIL (SPIR-V road); after (nvk-6 + plugin-dev-4): prod 7/7,
  dev 5/5 (+4 skipped), SPIR-V road 7/7 (w39/cards/*-p4-*).

## AFTER (the measure again; NVK w39/nvk-6, plugin w39/plugin-dev-4 = everything incl. part 4)
- plugin set 270/279 (96.77 %): left 9 = refused by both by design 4, no oracle 2 (rk26_fs, textFragment_watchPreview:
  asked to find there is no oracle; then made on the road in production), r_kept* 3 (64-bit/store in a doubtful kept
  buffer: the translator's element form decides an access at the buffer's end: information AIR does not carry).
- rt cards 8/8, tg 4/4, MetalAbyss 85/85 (PASS 63, FAIL 0).
- cache plugin form 10,797/10,799 (textFragment, textFragment_watchPreview), wsp 211/211, wsfc 26/26, ca 192/192,
  desk 456/456, fcp 4,741/4,742 (textFragment). Every set: 12,049/12,060 = 99.91 %.
- Host tests: test_air_nir_plugin 88 ok (its lazy_off check follows nvmtl_air_nir_lazy_no), refusal reasons 5 arms,
  registry selftest 41/41 and check 0 problems, test_no_translator 14 ok.

## The end (commits)
- e6944ae5 code (pushed), f432d449 docs (AIR-TO-NIR.md round 29, phases, what still reads; CHANGELOG; notes; the host
  test's lazy check), then part 4 as ONE last commit (NVK no-oracle checks, plugin production retry, tools' VALIDATE,
  cards, its docs, the NO_ORACLE registry row) so it can be reverted alone.
- Full set (w39/cp, logs/r29/cp-end.log): road 234/10 skipped, SPIR-V 233/11, exp 232/12, robust 122/2 both, dumps 92
  equal, fetch modes same bytes, WS marker trio, fetch-direct, shared events, debug layer 9/9 + vft 0 messages, no SPIR-V
  20 pass + 3 r_kept* ask, mipmaps, ntx-a8 2/2, rt 46/46 both equal, tg 9/9 both equal, reflection card as round 28.
  Calibration 140/140, 59/60 (tile refused), 60/60; 0 binding failures in 260 reports. Counters 0/0/0/0 throughout.
- Sweeps end (logs/r29/*-end.*): bugs 0, reflections different 0 everywhere; debt cache 24->22 (phis 22), ws-fc 3, ca 2,
  desk 1, fcp 6 (=: vfx_post_process closed, custom_mesh_vert added), wsp 3; T& 12->10, total 36->34 buffers, 34->32
  functions. fcp: equal 4,741, refused 1 (textFragment, no-oracle class passed).

## NEXT
- Phis 22: renumber the planner port's graph so normalize_switch_bypass_merges' synthetic blocks sit in layout order,
  then port it (blocks.rs:1822-2060) and "not one ret / the plan budget".
- T& left: a GEP of a packed struct (debug_color_line_vert, custom_mesh_vert), the first-index-walked / bad-use cases.
- Unbound 2 (particle_mesh_vert b3/b13): the translator's folding of the helper that reads them.
- r_kept* (64-bit/stores in a doubtful kept buffer) need the translator's element form: information AIR does not carry
  (reported); the translator's library is opened per process for the cache tag and the library index (a tag of the
  road's own would let a plugin start without it).
- Carried: the checked limit on a kept buffer's base address.
