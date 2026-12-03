# AIR-to-NIR round 25 progress (w34)

Brief: w34/instructions.txt (coordinator's round 25, from Isaac's message of 2026-12-01 20:37Z: classify the debt, the
reflection without the translator's inliner, VFX's constants, Winograd without lengths). Branch
claude/project-thread-gxf7qa, start 2453b2dc. caffeinate pid in w34/caffeinate.pid (started ~20:42Z). Counters 0/0/0/0
at the start and after every run. Installed: 3.0.49 (nothing installed this round).
Tools: w34/rebuild-lib.sh (logs/r25/rebuild-lib.log), w34/sweeps.sh TAG NVK and w34/sweep.sh NAME NVK [LIST] (logs/r25/
*-TAG.*, with --debt-groups against w34/debt/r24-<list>.debt.json or DEBT_PREV), w34/debt/run1.sh TAG NVK LIST...
(each function alone with NVMTL_AIR_NIR_DEBUG), w34/debt/classify.py, src/tools/air-nir/debt_groups.py,
w34/refl/run.sh TAG NVK (the 284 that took the translator's reflection), w34/refl/delta.py, w34/reflcard.sh,
w34/rtcards.sh, w34/tgcards.sh (-nolen cases), w34/cp-runs.sh (the full set), w34/package.sh, w34/sign.sh.
NVKs: w34/nvk-1 (part 1), nvk-2 (parts 1-4, "Unused before inlining"), nvk-r2c (the splice rule, flag kept),
nvk-r2d = nvk-end (the frontend's reflection taken; the round's last frontend, commit c3beeb66).

## 1. The debt, classified: DONE
- Round 24's 113 functions / 115 buffers, each run alone (w34/debt/t1/*.log: the new "k25 want" debug line), with the
  translator's modules (w34/debt/d0/*/spv + kept_facts.py). Joined: w34/debt/t1-class.tsv; baselines by group
  w34/debt/r24-<list>.debt.json.
- Translator's rule: no index reaches data 101; no runtime array 12; no StorageBuffer root 2.
- Frontend's reason: a helper's parameter 69 (53 alone, 16 with a phi: GL gld.tex_info_get_swizzle(info, 0..3)), a phi
  42+, an air.* math call 11 (convert, fmax/fast_fmax), a load through a buffer 1.
- Closed: G1 air_pre_param_data (a parameter is data only through its calls' arguments), G3 air_pre_value_intrinsic
  (air.convert.*, air.[fast_|native_]fmax/fmin/max/min/clamp/floor/ceil/round/rint/trunc). Named blocks read by the
  planner port as "%<name>".
- p2 (w34/nvk-2, logs/r25/*-p2.*): KBUG 0 on every list; debt cache 97 -> 44, WS constants 3 -> 3, CA 4 -> 2,
  desktop 1 -> 1, plugin form 8 -> 4 functions (10 -> 6 buffers): 113 -> 54 functions. By group: no-data|phi 42,
  no-rta|phi 8 (cache 2, WS 3, CA 2, desk 1) + plugin 2, no-rta|load-buffer 1, no-rta|- 1, no-root|phi 2.
- The rule: sweep.py --debt-groups prints the debt by group and its change from the last round; docs/AIR-TO-NIR.md.

## 2. The reflection without the inliner: DONE
- Experiment (nvk-2, "Unused" for every dead parameter, air_rf_dead_param): 57 equal (the plugin form's), 227
  different (cache 203, WS 4, plugin form 20), key bindings[].access.
- Delta: the translator's text inliner (lower_resource_object_fields) runs only with a texture/sampler argument,
  "alloca " and "store ptr" in the text, splicing internal/@gld. helpers; the 227 are texts it leaves alone. Applied
  only that (air_rf_dead_spliced): nvk-r2c 284/284 OWN-EQUAL (logs/r25/refl-*-r2c.*); nvk-r2d takes the frontend's
  (REFLECT_ACCESS only where the inliner runs and a helper on the way is not internal: met nowhere): 284 equal.

## 3. VFX's probe_grid: DONE
- A function constant (int3 MTL_FC_INIT_5_Dv3_i, air.fc_initializer, copied by the static initializer into
  @_ZL10probe_grid). Fix: the static-initializer fold checks the store size (12), not the ABI size (16).
- Cache keys "nir1"/"nrf1" carry f->_fc. Cards plugin_run fc_vec_a/b/none (MUST_ROAD|NO_SPIRV).

## 4. Winograd without lengths: DONE (measured; the 16 stay on SPIR-V)
- Ground truth: scratch translator (w33/cargo-target-scratch, NULLMOTH_SCRATCH_TG_DUMP; tool xt.c in the scratchpad):
  14 raw uint[2048] 8192 B, 2 half_intermediate half[512] 1024 B.
- air_tg_before_passes, first rule: 8 equal, 2 different (half_intermediate), 6 undecided; the vector-load rule is not
  decided now: 0 of 16 decided. tg card: tg_mixed/tg_half decided 8192 = translator's (raw, param-connected).
- Pitfall fixed: t->layout NULL without constants (SIGSEGV in DataLayout::getAlignment, 6 crashes in p2's cache).

## 5. Not done (notes in docs): custom_mesh_vert (the translator's rewrite of a pointer used as a value), textFragment
   (no oracle: Isaac's call), element forms of own-kept buffers, argument buffers indexed with data.

## End (2026-12-01, 17:12-17:52 -05)
- Sweeps (w34/nvk-end = out/nvk-build at c3beeb66, logs/r25/*-end.*, counters 0 before/after each list):
  cache 10,814: equal 5,959, refused 4,853, crash 2 (round 24's two), KBUG 0, DIFF 0, TRREFL 0 (191), debt 44 (97);
  WindowServer 211: equal 195, TRREFL 0 (4); its constants 26: debt 3; CoreAnimation 193: debt 2 (4); desktop 456:
  debt 1; plugin form 4,742: equal 4,708, TRREFL 0 (75), debt 4 functions / 6 buffers (8/10), refused 20, asking 2;
  VFX's 13 (plugin form): 13 equal (10); MPS's 16 Winograd: refused 16 (no length), as round 24.
- The debt rule's reading for this round: 113 -> 54 functions (115 -> 56 buffers), no group total rose; groups moved:
  the 16 "param;phi" are "phi" now (their parameter part closed), the WindowServer/CoreAnimation/desktop fixed_frag
  "call fmax;phi" are "phi".
- Full set (w34/cp-runs.sh, logs/r25/cp-end.log, w34/cp): road 223 pass / 7 skipped, SPIR-V 222 / 8, robust 118/118
  both, dumps 85 equal, fetch 4/4 in every mode with the same bytes, WS marker trio, fetch-direct PASS, shared events
  PASS, debug layer 9/9 + vft 3/3 both with 0 incorrect-binding messages, no-SPIR-V 14 pass + the 3 expected r_kept*
  asks, rt cards 14/14 both (outputs equal), tg cards 5/5 both (outputs equal; the -nolen pipelines on the road, on
  SPIR-V with nvk-3e), reflection card (w34/reflcard.sh, logs/r25/reflcard-end.log): 24 of 24 the SPIR-V road's
  bindings (one function's first line split by a NAK panic line in the log: joined, equal), pooling gradients made on
  the road, "its reflection is the translator's" 0 (26). Counters 0/0/0/0 throughout; WindowServer no GPU line.
- Host tests: test_air_nir_plugin 88 ok (logs/r25/host-test_air_nir_plugin.log); refusal reasons 5 arms; switch
  registry 0 problems.

## NEXT (round 26)
- The phi group (the debt's largest, 42 + 8): the planner's verdict for GL helpers past the port.
- The constant-reference block typing (no-rta) for constant buffers.
- The base-address check (Isaac 18:03Z point 3), carried from round 24.

## Package
- 3.0.51 built at 58381e29 (w34/package.sh, w3; 4:11; warnings 0; logs/r25/package-3.0.51-build.log), signed as 3.0.50
  (w34/sign.sh, AMFIAnchor leaf 42d3da3a, amfi/signing read only) into w34/signed: nullmoth-nvidia-3.0.51-air2nir.tar.gz
  sha256 ed7c6fb2be24b28323e12ca3c38b4c046a7c8d137ffa9d74b83e2cfeebc2473a (417,225,892 bytes), check_package: 587
  files. Not installed.
