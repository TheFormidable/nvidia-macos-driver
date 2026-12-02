# AIR-to-NIR round 28 progress (w38)

Brief: w38/instructions.txt (coordinator's round 28 from Isaac's 2026-12-02 02:48Z "sigamos con el air to nir"): what
breaks (the intersector's cull parameters), what covers (the functions the road still refuses), what cleans (the debt);
no package. Branch claude/project-thread-gxf7qa, start ef32afb0. Counters 0/0/0/0 before and after every GPU program.

## 0. The installed 3.0.52
/Library/NullMoth/driver-version 3.0.52, the kexts loaded (NVRM, NVRMFB, NVAccel, NVRMAGDC, NMXAudio), boot arguments
`keepsyms=1 nvfb=1 nvaccel=1 nvfbheads=4 -nvkmsnosmooth -amfipassbeta ipc_control_port_options=0 revpatch=sbvmm,cpuname
nvfbhidpi=1`. MetalAbyss `--only hardware_ray_intersection,texture_array_mipmaps`: PASS both (128 hits and 128 misses
verified; array layers, four levels, filtered sampling), "AIR a NIR: VERIFIED: all 2".

## 1. The cull parameters (what breaks)
- Layout measured from Apple's compiler (our probes, w38/cull): the four parameters (triangle, geometry, opacity cull
  modes, forced opacity) at the table's argument + 4 (+2 with a function buffer, +1 with user data), accept-any last
  (count - 3 with a function buffer), for primitive and single-level families with triangle, curve, world-space data,
  extended limits, motion and function buffers. `n - 10 .. n - 7` was single-level instancing's place: one early for a
  primitive structure.
- Fixed the same way in the translator (`meta/intersections.rs` `cull_mode_argument_index`, `accept_any_argument_index`;
  `ray_query.rs` `intersect_params`) and the frontend (`air_rt_cull_index`, `air_rt_any_index`).
- The intersection query had it too, in the translator only (the road refuses query objects): `reset_intersection_query`
  for a primitive structure has no mask; the mask came from the `i32 0` after the structure (no hit at all) and the four
  one argument late. `ray_query.rs` `reset_layout`: the mask only with instancing (255 otherwise).
- Tests: translator unit tests per family (`cull_parameters_follow_each_familys_layout`, 13 families;
  `round28_cull_tests`: 8 intersect families, 4 reset families). rt cards (`rt_card.metal` rt_prim with every option,
  rq_prim, rq_inst; 25 new cases): on 3.0.52's tree 32 pass and 9 fail on both roads with the same bytes (prim-cullback,
  -cullfront, -cullopaque, -opaque-cullopaque, -nonopaque-cullnonopaque; qprim-all, -any, -cullback, -cullfront); now
  41 of 41 on both, the same bytes, each equal to the CPU's hits (27 on the road, the 14 query cases on the SPIR-V road).
- Not carried (noted): `air.is_committed_triangle_front_facing_*` (a query reading it is refused by the translator), the
  bare `air.intersect` of an `intersector<>` with no tag.

## 2. What the road refused (what covers)
Census (logs/r27, first condition per function = the sweep's refusal reason):

| group | functions | first condition | now |
|---|---|---|---|
| WindowServer, the sweep's form without FC_VALUES | 16 | reads a function constant, or a stage input or output exists only under one, "the request has no function-constant values" | the plugin never asks so (`NVMTLAirNir.m:332` always sets FC_VALUES); in its form (made without constants) 211 of 211 equal |
| MPS `cnnConvWinograd_*` without lengths (plugin form) | 16 | "threadgroup argument 0 has no length": the vector-load rule 10, the walks through and without phis differ 6 | on the road: 16 of 16 the translator's length |
| MPSPermute3 (plugin form) | 2 | reads `transposePair0`, a static initializer's vector from a function constant | on the road |
| VideoToolbox `VTMTS*` (plugin form), not reflected | 14 | a function-constant gate the static initializer computes | reflected, 14 of 14 equal |
| custom_mesh_vert (plugin form, asks) | 1 | a pointer into kept buffer 5 used as a value | left (below) |
| textFragment(_watchPreview) | 1 + 1 | no oracle | stays refused (Isaac) |

The brief's 52 (16 + 20 + 16) counts the 16 Winograd kernels twice: they are 16 of the plugin form's 20.

- **Winograd.** The translator's typing, read from w33's scratch translator (`NULLMOTH_SCRATCH_TG_DUMP`, the text before
  and after its consumers) called as the plugin calls it (`nvmtl_translate_fc` with no constants): its text is the AIR
  unfolded (`fc_air_specialize.rs:21-23`), every helper variant inlined (float and half: raw, 8192 bytes), and
  `vec_scalar_merge.rs` rewrites a pointer component where a phi merges `half*` and `<2 x half>*` (a mismatch;
  `unify_mismatch_elem` one element; `rewrite_line` splits the vector loads, the GEPs of vectors become GEPs of halves):
  the two `half_intermediate` kernels `half[512]`, 1024 bytes. The frontend: `air_tg_before_passes` walks the unfolded AIR
  without constants; `air_vsm_build` ports the merge (classify 213-302, merge_arms, unify 666-681, rewrite 683-725; widen
  never reaches a threadgroup pointer, 422-466); the walk is run again with the rewrite. Oracle diff: the production
  translator's `Workgroup` variable (w38/wino/oracle16.txt, wgsize.py) against the frontend's: 16 of 16 equal.
  **Metal's semantics**: the kernel's accesses (NAK's shared-memory offsets in the no-oracle tool's assembly, validate
  mode, every check PASS; the AIR's constant offsets agree) reach 19,186 bytes (`half_intermediate`) and 9,444 bytes
  (`16x16_128`) and more: neither 1024 nor 8192 holds them; the length is the dispatch's, given to the
  threadgroup-memory variant, which took the road already. The pipeline without lengths is now the same on both roads.
  Cards: tg_card `k28-fcsel` (a function constant picks a float or a half helper), `k28-merge` (a loop's phi of an
  element pointer and a pair pointer); their `-nolen` cases must take the road: on 3.0.52's tree both FAIL (SPIR-V
  road), now 9 of 9 on both roads, the same bytes; the translator's lengths for them 8192 and 1024, the frontend's.
- **MPSPermute3.** `insertelement <2 x i8> <i8 0, i8 poison>, %v, 1` in its static initializer: the byte evaluator now
  knows a constant vector whose other lanes are known. It showed a SPIR-V road failure: the translator's
  `eval_static_rhs` split a select at every comma (`<2 x i8> <i8 1, i8 2>` read as 1; the emitter refused the global).
  Fixed in the translator (`split_top_level_operands`) and its frontend port (`air_tx_piece_top`). Tests: unit
  `a_select_of_a_vector_literal_is_not_its_first_lane`; plugin_run `r_k28_pair_a/b/none` (`metal/fc_pair.metal`): on
  3.0.52's tree b and none FAIL on the road (SPIR-V road) and a FAILs on the SPIR-V road (no pipeline); now 3 of 3 on both.
- **VideoToolbox.** `air_rf_gate_value` read the translator's gate value with `air_tx_gate`, -2 without requested
  constants; with an inexact static initializer (a switch) that made no reflection. Without constants the translator's
  reflection reads the AIR unspecialized: `air_tx_gate_unspecialized` there too. Test: plugin_run `r_k28_gate_none`
  (`metal/fc_gate28.metal`: a texture's slot and its gate from function constants through a switch; MUST_ROAD,
  NO_SPIRV): on 3.0.52's tree FAIL (the translator ran), now PASS on the road and on the SPIR-V road.
- **custom_mesh_vert** stays: the translator keeps buffers 4 and 5, and a pointer into 5 is used as a value; its rewrite
  of such a pointer is not ported (the AIR carries what it needs: porting work, not missing information).

## 3. The debt (what cleans)
- **Phis.** `data_dependent` (wrapper/src/buffer_addresses.rs:33-46) follows an OpPhi to its values (a seen set per
  access chain, :73). `air_pre_data` called every phi data; now a phi is data where one of its values is, but only in a
  function whose plan the planner port proves admitted (`air_pre_planned` = `air_k16_cfg`, its state saved): where the
  planner rejects a plan the relooper demotes the phis to Function variables, whose loads are data. Unguarded (measured
  as p3a): bugs 0 and the cache 44 -> 2, but not exact by construction; guarded (the round's code): the cache's phi
  group 42 -> 22. The 22 left: the port stops at "a switch bypass merge (normalize_switch_bypass_merges)" or "not one
  ret, or the plan budget" for the phi's function.
- **Constant `T&` block typing.** `air_k23_no_rta` accepts a constant buffer as a device one (stage_input's buffer
  typing reads no address space; a threadgroup buffer apart, :638); it closes none alone (its walk stops at "a load of
  another type than a scalar its pointer points at"); the group's 12 stay, their reasons moved off the phi.
- **Unbound** (particle_mesh_vert, 2 buffers): stays (the frontend's view of that gate is not ported).
- Debt by group (logs/r28/*-p3b.tsv.debt.*): phis 42 -> 22, constant `T&` typing 12 -> 12, unbound 2 -> 2: 56 -> 36
  buffers, 54 -> 34 functions; bugs 0 on every list. The new list (WindowServer in the plugin's form, made without
  constants: wsp) has 3 (no index reaches data, the frontend's budget), measured with 3.0.52's tree as well.

## The full set
- The full set (w38/cp-runs.sh, logs/r28/cp-end.log; NVK out/nvk-build = w38/nvk-9, translator w38/inst, the
  development plugin of 3.0.52 = w36/plugin-dev-1, its source unchanged): road 229 pass / 9 skipped, SPIR-V 228 / 10,
  the experimental switch 229 / 9; robust 122 / 2 skipped on both; dumps 87, 0 different; fetch 4/4 in all six modes and
  the 6 fetch dumps the same; WindowServer marker trio; fetch-direct PASS; shared events PASS (nowake exit 1 as
  expected); debug layer 9/9 and vft 3/3 under it on both roads (0 incorrect-binding messages); no SPIR-V made 15 pass
  and the 3 expected r_kept* asks; mipmaps PASS; rt cards 41/41 on both roads, 41 outputs equal; reflection card as
  round 27 (the road's reflections 0 the translator's); tg cards 9/9 on both, 9 outputs equal. Counters 0/0/0/0 before
  and after every run; WindowServer logged no GPU line.
- No-oracle calibration (w38/cal, validate mode, this round's translator): cache 140/140, WindowServer 59/60 (its tile
  function refused as in production), desktop 60/60: every check passed.
- Sweeps (logs/r28/*-p3b.*, code final but a debug line): bugs 0 and reflections different 0 on every list; the cache
  10,814 (equal 5,959, refused 4,853, crash 2: as round 27); WindowServer 211 (195 in the form without constant values,
  211 in the plugin's: wsp); its constants 26, CoreAnimation 193, desktop 456 equal; the plugin form 4,742: equal 4,740,
  refused 2. The no-oracle class: the same two functions, every check passed.
- Host tests: test_air_nir_plugin 88 ok, refusal reasons 5 arms, switch registry 0 problems; the translator's suite 2,556
  pass and the same 24 fixture-count failures as 3.0.52's tree (logs/r28/ttest-base.failed).

## Left, and why
- The debt's 22 phis: the planner port for a switch bypass merge and past one ret or the plan budget (GL programs).
- The constant `T&` typing's 12: the pointee walk for vector and structure loads (pointer_pointees beyond scalars).
- custom_mesh_vert: the translator's rewrite of a pointer used as a value into a kept descriptor.
- textFragment(_watchPreview): no oracle (production refuses it; the experimental mode makes it), as Isaac decided.
- Intersection queries on the road (`*_intersection_query.*`), `is_committed_triangle_front_facing`, the bare
  `air.intersect`.
- Not this round: a checked limit on a kept buffer's base address.
