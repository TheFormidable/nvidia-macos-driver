# AIR-to-NIR round 21 progress (w28)

Brief: w28/instructions.txt (with the 06:54Z addendum: Part C, the kept-buffer port, after Part B). Branch claude/project-thread-gxf7qa, start 0e7cec43.
caffeinate -dims on (pid in w28/caffeinate.pid).

| part | state | commit | tests | sweep |
|---|---|---|---|---|
| A. boot of 3.0.44 (w28/check): installed = w27/signed/pkgroot (71/79 same; the 8 others as every round: NVAccel = kexts/26, nvrm610.conf kept block, boost/ryzenadj/vulkan not installed); UUIDs NVMTLDriver 61783DE8, NVK 2D956D5F, translator 4289E29B (both copies), Zink GL F6BC6173; kexts NVRM E473E0F7 NVRMFB A21211CC NVRMAGDC 9589F468 NVAccel 9984B4D7 NMXAudio 1737D9F3. Boot 2026-11-30 01:42:00 -05 (06:42:00Z), session 9E71E358; lastgood 01:42:17 (seen = this boot), bootguard 01:42:52 good (WS 204 45 s). Safe start: no nvairnir in boot-args, NVAccelAirNir = Yes, 8 processes "AIR to NIR ON (NVMTL_AIR_NIR unset)", WS marker set 01:42:13.860 cleared 01:43:13.886, .airnir-compile empty in the 3 readable caches. Counters 0 0 0 0 (06:54Z). No Xid / recovery / device lost / AIR to NIR off / fallback; no WS GPU error; reports since boot: 1 (mds_stores .diag, microstackshots, not ours). SPIR-V road lines: 26, all "keeps as descriptors" (kept-buffer retries): WS 1 (fixed_frag_lpf_cpf), SecurityAgent 4, iconservicesagent 7, NC 3, Spotlight 5, dock.extra 6; no tile/imageblock/linked/mesh function | done 06:56Z | 0e7cec43 | - | - |
| B1. particle_gaussian_mesh: the mesh lowering takes the pipeline's constants (translator mesh_lower.rs lower_mesh_linked_fc + wrapper nvmtl_lower_mesh3; plugin nvmtl_mesh_lower_text_fc + plugin/nvmtl_fc_gates.h, a standalone copy of NVK's air_tx_* gate reading; NVMTLDevice.m nvmtlMeshVariant passes mf->_fc to both). Found and fixed: the "captures(none)" mesh handle was not replaced (every block written to block 0; an indirect draw's header overwritten -> a 1.2 s draw, no fault, cause found offline); mesh pipeline log line via nvlog_every | done 03:20Z | f34ff36c | Rust: cargo test mesh_lower (w28/ttest) 30 ok (4 new); C vs translator: w28/mesh/test_mesh_lower w28/inst/Contents/MacOS/libnvmtl_translate.dylib @w28/mesh/cases.txt -> 47 compared 0 different (particle_gaussian_mesh mode 0 lowers with its constants; modes 1/2 still refused: thread_position_in_grid behind an object/indirect); card w28/run.sh m8-nir/m8-spv (r_mesh r_mesh_ind r_mesh_obj r_mesh_inline r_mesh_inline_ind r_mesh_fc r_mesh_fc2 r_mesh_fc_ind) 8/8 both roads, att bins and mesh texts the same; round 20 plugin+translator (w28/runs/m3-old) FAIL 3 (do NOT run the *_ind tests with round 20 builds: the header overwrite makes a long draw) | sweep b1 (AIRSWEEP=w27/airsweep w28/sweeps.sh b1 w28/nvk-b1.dylib, logs/r21) |
| B2. uber_fragment 867b: its table's signature is (texture2d<half> x3, float2, half4, device uchar *, device uchar *); 4 functions of it written (w28/vft/rb867_*.metal); w28/vft/test_link_tables w28/inst/.../libnvmtl_translate.dylib @w28/vft/entries.txt: 7 compared 0 different (867b x4 + vft_tex x3), 2 declined = the translator refuses (no candidates); linked text w28/vft/linked/uber_867b.ll (w28/vft/full); reflection sweep with 7 constant values (AIRSWEEP=w27/airsweep w28/sweep.sh vft-uber867-fc w28/nvk-b1.dylib w28/vft/uber867-fc.txt): equal 7. Card: vft_tex (metal/vft_tex.metal, vft_tex_fx.metal; the 867b ABI with three textures handed to the linked function, exact CPU values) passes road (NO_SPIRV + NO_LINK_XL) and SPIR-V road (w28/runs/vtx-*). A render of RenderBox's own uber_fragment is not made: its state is RenderBox's | done 03:45Z | (next) | - | - |
| B3. multiview fraction (round 19's note): not multiview's: nvk-macos's NAK u2f pass (speed267 patch_u2fmagic) built fadd(0x4B000000|x, -2^23) inexact; fast math folded a following + 0.125 into the -2^23 constant. Fix nvk/nvk-u2f-exact.patch (builds it nir_fp_exact), in the 3.0 chain before nvk-air-nir, rehearsed (w28/rehearse/rehearse.sh: whole + each upstream fix left out, no fuzz/offset), tools/test_nvk_chain.py REHEARSED; applied to out/nvk-build (w28/nvk-b3.dylib) | done 04:20Z | b70577ee | card: r_amp_frac (NVMTL_VERTEX_AMPLIFICATION=1) + u2f_frac pass both roads (w28/runs/amf2-*, u2f-*); with w28/nvk-b1.dylib (round 20's NVK code) both FAIL; test_nvk_chain.py PASS, test_switch_registry.py 0 failed | sweep b3 after B4 (NVK changes again) |
| B4. rgb565 unpack (air.unpack.unorm.rgb565.v3f32: MoltenVK's cmdCopyBufferToImage3DDecompressDXTn and ...TempBufferDXTn): STOPPED, needs Isaac: Metal's definition (which bits are x, y, z, and how a 5/6-bit unorm becomes a float) is not on this Mac: the toolchain's metal_pack only forwards to the builtin __metal_unpack_unorm_rgb565, the frontend (GPUCompiler) maps it to the AIR intrinsic, no Apple GPU here to measure it, and the spec is a PDF download (a download needs his OK; web search snippets do not give the layout). MoltenVK's use (x packed straight into byte 0 of RGBA8 from a BC1 endpoint) suggests x = bits 15..11, but that is an inference, not the definition. Both roads keep refusing it (the translator refuses it too) | stopped 04:45Z | - | - | - |
| B5. what the sweeps still refuse (b1 sweeps = round 20's end: cache 5958/0/4854 crash 2, WS 195/211, WS fc 26, CA fc 193, desk 456, plugin form 4652 equal / 57 different / 14 not reflected / 19 refused; logs/r21/*-b1.*), by reason: (1) 57 different bindings[].access: the kept-buffer port's folding (Part C item 6); (2) 16 MPS cnnConvWinograd_* refused "threadgroup argument 0 has no length": a `void` [[threadgroup(0)]] pointer (no air.arg_type_size), whose default length on the translator is 512 elements of the element type its opaque-pointer typing gives the parameter (stage_input workgroup_array_elements); the frontend has no such typing, and the plugin makes length variants only of a road base pipeline: NOT done (needs the translator's pointee recovery ported); (3) 14 VTMTS* (VideoToolbox) not reflected: a gate its static initializer computes, asked without constants; VideoToolbox makes them with constants (a constant the sweep does not give: excluded); (4) 2 transposePair0: a constant the sweep does not give (excluded); (5) 1 a pointer into a kept buffer used as a value: kept-buffer domain (Part C); cache: 13 instance acceleration structures (out of scope), 4 visible function tables and 1 color_conversion.MTL_VISIBLE_FN_REF (the sweep asks them unlinked; the plugin links first: round 20 / B2), 2 rgb565 (B4, stopped); every other cache and WindowServer refusal is a constant the sweep does not give | done (nothing exact left) 05:00Z | - | - | - |
| B6. docs Phases rewrite: at the end, with the round 21 section (docs once, at the end) | pending | - | - | - |
| C1 (kept port, item 1: composite_color's route) | in progress (analysis; no code committed) | - | see "C1 notes" below | - |

## C1 notes (2026-11-30 ~06:30Z, for the session that goes on)
Oracle set: w28/kc/cc-desk.txt (the desktop's 169 records of primitive_gradient/mask_color/accumulator_gradient/alpha_effect/
primitive_image fragments, from w20/desk-records.txt); 43 ask. Port reasons (NVMTL_AIR_NIR_DEBUG=1 airsweep, kept_port_reasons.py,
w28/kc/cc-debug.txt): 37 "an argument kind not ported (a disabled argument used N)" (N=7 RB::Shader::Tables (has_tables),
4 GradientStopsSmall constant buffer, 5 large_stops device buffer, 3/6/8), 6 "a switch of no case or of more than 16" (mask_color:
composite_color's blend switch). Translator dumps: AIRSWEEP_SPV_DIR=w28/kc/spv2 over w28/kc/pg40.txt (40 gradient records), pairs of
dump/reason/answer printed by the python in this session (pg40.out: SPV line then DSC line per record); kept_facts.py GRAMMAR (the
spirv.core.grammar.json under r5/cargo-home) on them: the gradient's b3 (large_stops) is KEPT where its index needs a load of
storage class 7 (Function: the construction's variables), not kept where the module is not constructed -> the answer is the
construction (round 18's composite_color route), the disabled argument is only the first blocker.
How the translator treats a disabled pointer argument (read, not ported): stage_input/mod.rs binds ZeroPointer =
zero_private_var (an unnamed Private variable, null initializer); resources/collapse.rs splices the parameter's uses with it and
rewrite_private_zero_root_loads (resources/rewrites/private_atomics.rs) makes a load of the variable or of a pure alias (CopyObject,
Bitcast, a Phi/Select all of whose values are, a helper parameter every call passes one) a CopyObject of a null constant;
transform's neutralize_private_placeholder_access_chains (passes/access/private_memory.rs, transform lines ~465 and ~613) makes every
AccessChain/Select/Phi rooted at an unnamed null Private variable a CopyObject of a per-type zero placeholder; in the final modules
(w28/kc/spv2) no such variable is left: every load through the disabled argument reads a constant, NOT data. So the exact rule is:
loads through a disabled pointer are constants (the frontend's index walk must not count them as data; air_pre_sure_data must not
count them as a buffer load: check what p->ptr maps for a gated argument), and the budget ids of what replaces them (constant
directly or a CopyObject of it: 000001.txt has 43 CopyObjects of constants) must be read from the dumps before the walk counts
them. A first try that treated those loads as data was wrong and is not in the tree.
Next for C1: (1) the disabled-pointer rule above (uses: GEP/select chains of the argument alone, loads, helper call arguments;
no stores, atomics, phis mixed with other pointers); (2) the construction question: whether constfold (native/constfold: prune.rs
prune_constant_cfg -> eval.rs forward_eval (IEqual/INotEqual/U*/S* compares, Logical*, Bitwise And/Or/Xor, ShiftRightLogical,
IAdd/IMul/ISub at the result width, Select, Phi meet, CompositeExtract of a CompositeConstruct of constants or of a vector global's
load, UConvert/SConvert/Bitcast only of 0, Load of a global constant), fold_branches, prune_unreachable, collapse_trivial_phis,
collapse_constant_selects, dce) leaves the entry with no unowned header or back edge once inline_all_emitted_helpers spliced
composite_color (emitted with inferred merges, its switch as lower_unstructured_switches' ladders); construct_cfg_functions_module
(native/rewrites.rs) then restructures nothing. composite_color's switch operand is `and (extractvalue RenderState, 0), 63`,
RenderState built in the entry as `insertvalue poison, i32 (load shader_state.N), 0` (a folded constant): how the translator emits
that insertvalue (CompositeConstruct of the constant or CompositeInsert into undef) decides whether forward_eval folds the switch.
| C1a. a disabled buffer argument read in code the constants keep: air_k21_zero_uses (nvk_air_to_nir.c) follows GEP/cast/select/phi chains of the argument alone, loads, defined-helper arguments; the port never decides from those loads | done 08:05Z | (this commit, see git log) | card: r_k21 NO_SPIRV pass (w28/runs/k21-nir), old NVK w28/nvk-b3.dylib FAIL (SPIR-V made), SPIR-V road pass, corrupt fail; airsweep KSELF SAME (w28/kc/k21.tsv); stress 37/0, fc 52/0 (w28/stress-c1a, w28/fcstress-c1a) | sweeps c1a (logs/r21/*-c1a.*) = b1: cache 5958/0/4854 (kept 269 SAME), WS 195/211 (6), WS fc 26, CA fc 193, desk 456 (1), fcp 4652/57/14/19 (2); desktop's composite_color records: 42 of 43 now stop at "a switch of no case or of more than 16" (w28/kc/cc-debug4.txt) |

## C1b notes and NEXT (for the session that goes on; written 2026-11-30 ~08:15Z)
State: B1-B5 done and pushed (f34ff36c, 6b788b23, b70577ee; B4 stopped for Isaac); C1a done (dafb067e). Not done yet: C1b and
C2-C7, then B6 (docs Phases rewrite) with the round 21 docs, the full set, ONE package 3.0.45 (code that ships changed since
3.0.44: plugin mesh lowering + nvmtl_fc_gates.h, translator mesh_lower.rs + wrapper nvmtl_lower_mesh3, NVK nvk-u2f-exact.patch
and the frontend's air_k21_zero_uses), signed as 3.0.44 into w28/signed, CHANGELOG, report. caffeinate still on (w28/caffeinate.pid).
Dev builds: out/plugin-dev (all B parts), out/nvk-build (B3 patch applied to its mesa tree + C1a frontend), w28/inst (translator
with B1). Scripts: w28/run.sh NAME INST [ENV..] -- TESTS (card), w28/sweeps.sh TAG NVK (AIRSWEEP=w27/airsweep), w28/sweep.sh,
w28/xbuild.sh, w28/ttests.sh, w28/mesh/test_mesh_lower (cases w28/mesh/cases.txt), w28/vft/test_link_tables (@w28/vft/entries.txt),
kept-port stress: src/tools/air-nir/kept-port-stress/run.sh OUT NVK XLATE w27/airsweep (37/0), run_fc.sh (52/0).
New card tests this round: r_mesh_inline, r_mesh_inline_ind, r_mesh_fc, r_mesh_fc2, r_mesh_fc_ind (render), vft_tex, u2f_frac
(compute), r_amp_frac (NVMTL_VERTEX_AMPLIFICATION=1), r_k21 (NO_SPIRV). Never run the *_ind mesh tests with round 20 builds (a
1.2 s draw: the header overwrite B1 fixed).
C1b, observed: in the translator's final modules of the gradient records (w28/kc/spv2: 000001 not kept, 000002 kept 0x8)
the structure is the same (5 OpSwitch, 8 BranchConditional, 11 SelectionMerge, 2 LoopMerge, 2 Function variables); b3
(large_stops) is KEPT where its index needs a load of a Function variable (kept_facts: needs=...:load:7), so the kept answer
follows which gradient sampling path the shader-state constant picks (sample_stops_binary's pointer-phi loop vs
sample_stops_uniform) and which values the construction (finish: canonicalize -> prune_constant_cfg_module_if_changed ->
construct_cfg_functions_module (selected: ownership_plan_rejected_functions + post_lowering_cfg_construction_functions by
name, every function with an unowned selection header (unowned_selection_header_labels: a BranchConditional/Switch block
without a merge right before it, unless a target is a declared boundary) or unowned back edge, owned_function_construction_error;
minus one-block functions) -> owned_cfg rematerialize_nondominating_pure_uses and restructuring) turns into Function variables.
The port's current stop on these 42 records: "a switch of no case or of more than 16" (composite_color's blend-mode switch,
~50 cases). Porting C1b = the planner's rejection of composite_color + the construction's variable placement (owned_cfg) for the
entry once inline_all_emitted_helpers spliced the helpers; the oracle is kept_facts on AIRSWEEP_SPV_DIR dumps (needs field).
Then C2 (CoreAnimation fixed_frag: an argument gate its static initializer computes through a phi; planner rejections), C3
(pointer phis and selects: the path stages; phi_merge.rs/phi_provenance/raw_select), C4 (copied regions with loops, shared
merges), C5 (GL's large functions), C6 (the 57 plugin-form reflections: bindings[].access through the translator's FC folding),
C7 (m2v_mesh_vs: buffer 30 indexed by a loaded index).

## C1b findings (session 3, 2026-11-30 ~09:20Z)
- B4: Isaac has not yet approved the spec download in a message that reaches this session (coordinator relays only);
  B4 stays refused on both roads until he does.
- The 43 asking composite_color records by module (w28/kc/cc-desk.txt + cc-debug4.txt): primitive_gradient 31,
  accumulator_gradient 4, alpha_effect 1 (all three have pointer phis/selects in the gradient helpers: sample_stops_binary
  and Gradient::color's GradientStopsSmall loop -> item 3 needed too), mask_color 6 (no pointer phis; answer b2 not kept),
  primitive_image 1 (still "a disabled argument used 7").
- Gradient answers follow the shader-state mode ((fc0 word0 >> 25) & 3): modes 2/3 b3 = large_stops KEPT (data: alloca
  loads, load:7), modes 0/1 b3 = GradientStopsSmall (same buffer index 3, FC-gated pair) not kept (index phi of the
  lowered pointer phi, no data, n<=20). Helpers: walk tool scratch walk.py (per chain: reachable ids, data sources).
- The translator's route (METAL2VULKAN_RETRY_DEBUG=1 METAL2VULKAN_RELOOP_WHY=1, METAL2VULKAN_PHASE_DUMP=prefix gives
  per-phase SPIR-V): composite_color is 172/173 blocks after its switch ladders -> exceeds_local_structured_plan_budget
  -> skip_source_cfg_construction: no plan attempted, merges inferred (infer_branch_merges / infer_bounded... /
  infer_switch_merges_bounded), spliced by inline_all_emitted_helpers (passes/emitted_inline). The struct args
  (RenderState, FC literals) reach the spliced body as OpConstants; at finish prune_constant_cfg (forward_eval +
  fold_branches (BranchConditional only, removes its SelectionMerge) + prune_unreachable + collapse_trivial_phis)
  folds every ladder rung and branch of composite_color: the mask_color final module is 13-14 blocks, composite_color
  a straight chain; construct_cfg_functions_module selects nothing (no NEST/REMAT/RELOOP lines), phis stay OpPhi.
  primitive_distance (103 blocks, gradient/image modules) is planner-rejected (ordinary + construct tree).
- Why it matters: if the entry were constructed, reloop_nest demote_phis makes every phi a Function variable (load:7 =
  data) and the relooper spills cross-block values: not-kept answers could flip. KEPT answers are monotone under
  construction but need the primary tier (construction failure -> raw tier -> nothing kept) and the data chain live
  after the finish fold. So the port needs "construction selects nothing" for sure.
- Plan C1b-1: a value-only helper the planner cannot plan, whose spliced region the finish fold reduces to a straight
  line (every surviving block an unconditional branch, layout increasing along the path, no loop), is a one-block
  helper for the decision. Port: F's unstructured block order (lower_switches in place, reorder_forward_local_def_blocks
  a no-op required, privatize_reused_emitted_merge_targets: read), the splice's layout (emitted_inline inline_one_call),
  forward_eval on the emitted forms with the call's constants, fold to fixpoint. Oracle: a retry-debug line in
  construct_cfg_functions_module (selected functions and why) + the airsweep KSELF compare.

## C1b state at the stop (2026-11-30 ~09:25Z; the Mac is being restarted into Windows)
No C1b code written yet: analysis only (above and here). Tree = dafb067e + this notes commit. Nothing half done.
What C1b-1 must port (all read in the translator source, ready to write in C, new air_k21_* code beside air_k16_*):
1. F = a live helper air_k16_cfg cannot model, value-only (no pointer-typed param/result/instruction; calls only to air./llvm.
   declarations with non-pointer operands, none of discard/barrier/atomic/fence/write), acyclic, its live blocks (k18 view;
   "a branch the folding leaves on a literal" refused) in a topological source order (every live edge forward).
2. Switch ladders as emit_function does: lowering only when switch_default_is_inferred_merge(f.blocks) (construct_tree
   enabled on the primary emission); per switch needs_ladder = no inferred merge || merge == default ||
   switch_case_order_requires_ladder (air_k16_switch_merge / air_k16_case_order_ladder, but on a dynamic graph: >128
   blocks, ~50 cases); normalize_switch_bypass_merges refused. Rungs sit right after the switch block, pass-throughs
   (privatize_reused_emitted_merge_targets, synth_unique_selection_merge_*) right before their target: a topological
   source order stays topological, reorder_forward_local_def_blocks is a no-op.
3. The splice (passes/emitted_inline inline_one_call / inline_multiblock): F's blocks right after the call's block, then
   the continuation (phi of the returns); an extractvalue of an F parameter is elided when the call argument resolves
   (resolve_inserted_object through insertvalue = CompositeInsert / CopyObject chains, path prefix rules) to the inserted
   object: RenderState fields become the FC literals. Call-site position: part 6's rule (block ends in br/ret, no header).
4. The finish fold (constfold/prune.rs prune_constant_branches_impl with sweep_dead_values=false: forward_eval (eval.rs:
   consts = OpConstant of one 32-bit word / true / false / int null; IEqual, INotEqual, U* compares (ucmp_fold),
   S* (scmp_fold by width), LogicalNot/And/Or, BitwiseAnd/Or/Xor, ShiftRightLogical, IAdd/IMul/ISub masked to width,
   Select by a constant condition, Phi meet of all present incomings, CopyObject, U/SConvert and Bitcast only of 0,
   CompositeExtract of known composites, Load of constant globals), fold_branches (BranchConditional only, drops its
   SelectionMerge; LoopMerge blocks skipped), prune_unreachable, collapse_trivial_phis; outer loop to a fixpoint).
   Model it as a greatest fixpoint over F's reachable blocks; a value of uncertain emitted form = not constant
   (selects of i1: all three operands constant; zext/sext/trunc: only 0; i8/i16 literals with the high bit clear; no i64).
5. Claim: every reachable block of the spliced F ends in an unconditional branch or a folded one (ladder rungs with a
   constant selector included; a reachable unlowered OpSwitch refuses) -> F's region is a chain, no header, no back
   edge; construct_cfg_functions_module selects nothing (planned functions stay valid after the fold) -> phis stay
   OpPhi, the SSA walk of the existing port applies; F's values are never walked (calls of defined functions refused).
6. Wire: in air_k16_part1, an F that passes is skipped like a one-block helper (params in param_of, not in multi);
   its call sites checked with part 6's rule. Oracle: add a retry-debug line to the translator's
   construct_cfg_functions_module (selected functions, why) and compare with the port's claim over w20/desk-records,
   r5/cache-all, the WS/CA sets (w28/sweeps.sh) + KSELF different = 0. Test: an r_k21b render test with a value-only
   >128-block helper (a 50-case switch on a function-constant field) and a byte buffer indexed in the entry
   (mask_color's shape), NO_SPIRV, both roads byte-identical; fails with w28/nvk-c1a.dylib (asks).
First target: mask_color_fragment (6 desk records, b2 not kept; only composite_color unplanned). The gradients
(primitive_gradient 31, accumulator 4, alpha_effect 1) also need item 3 (pointer phis/selects of sample_stops_binary and
Gradient::color's GradientStopsSmall loop) and primitive_distance (103 blocks, planner-rejected).
How to look at the translator's route: METAL2VULKAN_RETRY_DEBUG=1 METAL2VULKAN_RELOOP_WHY=1 (planner lines; NEST-*/REMAT/
RELOOP lines appear only when construction runs), METAL2VULKAN_PHASE_DUMP=<prefix> (SPIR-V per pass phase; p-06 is the
module right before finish), AIRSWEEP_SPV_DIR (final module), spirv-dis at ~/nullmoth-claude/toolchain/bin,
GRAMMAR in w28/grammar.env, src/tools/air-nir/kept_walk.py (per chain: reachable ids, data sources).

## C1b-1 written in the cloud (2026-11-30 ~10:10Z; the Mac is in Windows) — NOT yet seen on real functions or the card
Isaac restarted into Windows at ~09:25Z and asked for the work to go on in the cloud. Done there, on Linux (host NVK on
the drm shim + the translator as a .so + airsweep; recipe in the project files, `nullmoth/harness/kept-linux/README.md`):
- `nvk/air/nvk_air_to_nir.c`: `air_k21_build` / `air_k21_folds` (+ `air_k21_const`, `_transfer`, `_resolve`), wired in
  `air_k16_part1`: a helper `air_k16_cfg` cannot read is tried as "a helper past the plan's budget"; its call sites obey
  part 6's rule and each must fold to a straight line. Decided buffers are reported as `part 7` in the debug line
  (`pre_part7`); the reason of a refusal is `<air_k16_cfg's>; as a helper past the plan's budget: <why>` or "a helper past
  the plan's budget that a call's constants do not fold to a straight line". K16 limits untouched (a graph of its own).
- Translator: one retry-debug line in `construct_cfg_functions_module` (`construct: selected=N named=N functions=N`).
- `tools/air-nir/kept-port-stress/gen_chain.py` + `run_chain.sh`: 156 modules as LLVM text (60 written by hand, 96 random
  helpers), Linux: failed 0; chain 85 (each: KSELF SAME, `construct: selected=0`, and the translator's module holds only
  the conditional branches outside the helper: cases.txt's third column, 0 for a one-block caller, 1 for a selection or
  a loop, 2 with a helper with a selection in between), refuse 69 (40 of the random ones are functions the translator's
  construction takes, `selected=1`: the hazard the rule exists for; `via_helper_param` is a selector that is a literal
  only once two helpers are spliced: the translator folds it, the port refuses, which is the safe side), other 2.
- Function constants on Linux (2026-11-30, after the first write): 17 of those modules declare two constants (a uint,
  a bool) in Apple's form, written by hand after translator/tests/fixtures/gl/texture_env_three_sites_behind_a_switch.ll
  (the constant's own global `@_ZL4word`, the initializer's `@_Z4word.MTL_FC_INIT_0_j` in section air.fc_initializer,
  the static initializer in section air.static_init that copies one to the other, `@llvm.global_ctors`), and cases.txt's
  fourth column gives the request's values (airsweep's "path<TAB>entry<TAB>index=hex"). The folding view substitutes
  the loads of `@_ZL4word`, and `air_k21_*` reads them: the selector the constant, an expression of it, a structure's
  field, a boolean parameter, the arm a call is in (decided, same as the translator). A first try that read the
  initializer's global in the function itself (not Apple's form) has no folding view: the translator folds it in its
  last constant fold, the port asks (`fc_raw`, refuse). One thing the run found and this changes: a helper that reads
  the constant itself (a load the folding substitutes) was refused as memory; `air_k21_build` now takes a load that has
  a substitution (the translator's function has no such instruction), any other load still refuses (`fc_in_helper*`).
  A request without the constants' values is refused by the translator's reflection: nothing to compare, no case.
What the Linux run does NOT cover, for the Mac session:
1. Function constants as Apple's compiler writes them: the 17 modules above are that form by hand, not its output
   (tbaa, the implicit predicates, a derived constant's initializer are not in them). Real composite_color depends on
   it (RenderState from FC literals): run_fc.sh's set and the real records are the check.
2. Real functions: the 6 mask_color desk records first (w28/kc/cc-desk.txt), then `w28/sweeps.sh` over the desk,
   cache and WS/CA sets with KSELF different = 0, and the two older stress sets (run.sh 37/0, run_fc.sh 52/0) for
   regressions. If composite_color is still refused, the debug line now says which of the rule's conditions fails
   (a named block, a loop or a non-forward block order, a call that is no value function's, a switch not on 32 bits,
   a switch the translator keeps an OpSwitch, a value form the fold does not read...). Extending the forms: measure the
   emitted form first (METAL2VULKAN_PHASE_DUMP), then add it to `air_k21_transfer` and a case to gen_chain.py.
3. The card: `r_k21b` is WRITTEN but was never compiled (no Apple compiler in the cloud): tools/air-nir/metal-render/
   r_k21b.metal (a noinline helper of plain values, a switch of 52 cases on a field of a structure the entry fills from
   function constant 0 = 37 << 25 | 5; the entry reads a constant buffer at a self loop's counter, as r_k17b) and its
   entry in render_tests.h (rk21b_setup / rk21b_check: (s * s + 38/64) * 0.5; .road = true). To do on the Mac: compile
   it, look at the helper's AIR (a C twin through clang 18 -O2 keeps the switch, 53 blocks, default = the merge; how AIR
   passes the structure by value is the open point: first-class, flattened, or by pointer, which the rule refuses), run
   it NO_SPIRV on both roads (byte-identical) and check it fails with w28/nvk-c1a.dylib (asks). If the port refuses,
   its debug line says which condition; adapt the test or the rule, never the expectation.
4. `run_chain.sh` on the Mac: `run_chain.sh OUT NVK XLATE w27/airsweep` (LLVM defaults to the bundle's).
Known limits of C1b-1 (refused, the translator is asked): the helper called from a one-block helper; a helper that
calls a defined function; pointer parameters (the gradients' sample_stops_binary: C3); selects of booleans, shl,
trunc, 8/16/64-bit values as constants; a kept OpSwitch on a constant (fold_branches folds no switch); more than one ret.

## B4 (rgb565) finding, from the cloud (2026-11-30 ~09:40Z)
Isaac approved the download (09:09Z "baja la especificación de Metal para rgb565"). The Metal Shading Language
specification (section 6.15, tables 6.24/6.25; 8.7.1 table 8.6) gives the conversions (5-bit c / 31.0, 6-bit c / 63.0)
but NOT which bits are x, y and z. The translator's lower_pack_rgb565 (import ccfe6a2; the frontend's air_pack copies it)
puts x in bits 0..4, y in 5..10, z in 11..15; MoltenVK's MVKDXTnCodec.def reads unpack_unorm565_to_float(colour0) as RGB
for BC1 endpoints (R in bits 15..11). They disagree, so the unpack stays refused on both roads until Apple-origin
evidence settles it on the Mac: compile `unpack_unorm565_to_float((ushort)0xF800)` with `metal -O2` and read the folded
constant in the AIR, or find the definition of `air.unpack.unorm.rgb565` in the GPU compiler's runtime bitcode. If x is
the high bits, the existing PACK is wrong on both roads too (tell Isaac before touching it).

## On the Mac again (2026-11-30 17:32Z on, session 4)
Validated and extended on the Mac, everything with the translator's own module as the oracle (KSELF, the construction's
retry-debug line, the branch count of its module):
- `run_chain.sh` needed one fix to run under BSD sed (`\|` is GNU only: "part 7" never matched). Then 156/0, as on Linux.
- The desktop's real `mask_color` (6 records): `composite_color` is called by `composite`, a helper with branches, and
  its `ShaderState` reaches it through `composite`'s parameters. `inline_selected_helpers` splices the entry's calls
  only, so `composite` first, then the call its body brought, whose arguments are then the entry's values (its
  parameters remapped, its elided extracts their objects). Ported: `air_k21_folds_up` reads the fold at every chain of
  calls up to the entry, `air_k21_arg`/`air_k21_resolve` resolve a parameter or an extract of a spliced caller the same
  way. 3 of 6 decided. The other 3 (`floating_point_color` on) keep `composite_color`'s last branch (opacity == 1 on a
  runtime half): a triangle with its inferred merge. Ported: `air_k21_selection` (a triangle or a diamond of its own on
  the helper's unfolded graph: `infer_branch_merges`' first arms give it its merge, no external entry, no other header
  can take that merge) is left as an owned header. 6 of 6 decided, the same as the translator, construction 0.
- gen_chain.py: the splice through a caller (via_helper_param, _twice, _struct, _field, _rebuilt, and their refusals)
  and selections left (phi_hi now decided, left_triangle, left_triangle_false, left_two; left_shared and left_in_case
  refused): 168 modules, failed 0, chain 94, refuse 72.
- `r_k21b` compiled: Apple's compiler flattens the structure (the helper takes the mode as `i32`). Road with no SPIR-V,
  SPIR-V road, the same bytes; the round's C1a NVK asks. New `r_k21c` (mask_color's shape): the same, and the cloud's
  C1b-1 NVK asks.
- B4: Apple's own AIR runtimes of macOS 10.14 (AMD's `runtime.amdil.bc`, Intel's `runtime.igc64.split`, from the 10.14.6
  installer already on this Mac) define `air.unpack.unorm.rgb565` with x in bits 0..4: the translator's pack is right.
  The unpack is now in the translator (`lower_unpack_rgb565`) and on the road (`air_pack`), card `unpack565` exact for
  all 65536 values on both roads.
- Looked at, not done: CoreAnimation's `fixed_frag_lpf_cpf` (WindowServer's one retry) stops at its `has_dest_2` gate (a
  phi in the static initializer: the translator does not know it either); past it (a throwaway build) at `point_coord`,
  then at "more than 128 blocks": the translator's construction of a large entry. The gradients (31 + 4 + 1 desktop
  records) and `primitive_image` need the planner-rejected `primitive_distance` (the construction again), helpers with
  `unreachable` and pointer parameters, the pointer phis of `sample_stops_binary`. The mesh pipeline's `m2v_mesh_vs`
  stops at buffer 30's byte-addressed loads ("a buffer used, or indexed, in a way not ported").
