# AIR to NIR, round 24: progress notes

The moved frontend on macOS, then Isaac's order of 2026-12-01: what breaks (ray queries on instance acceleration
structures), what covers (MPS's Winograd kernels), the raster-order design for Windows, and what cleans (kept buffers
and reflections by the frontend's own analysis). The working notes of the round (w33/progress.md on the Mac), as they
stood at its end; docs/AIR-TO-NIR.md has the round's section and the Phases.

Brief: w33/instructions.txt (with Isaac's two updates of 18:01Z and 18:04Z: order 0, 1 (instance acceleration
structures), 2 (Winograd), 4 (raster order design, Windows), 3 (kept buffers and reflection by the frontend's OWN
analysis: debt allowed, bugs and reflection divergences block)). Branch claude/project-thread-gxf7qa, start 9362ea21.
caffeinate pid in w33/caffeinate.pid (17:57Z). Counters 0/0/0/0 at the start. Running: 3.0.49 (booted 07:54Z).

## 0. The moved frontend on macOS: DONE (2026-12-01 18:05Z)
- ./build-nvk.sh (build/build_nvk.sh as the packages call it, chain ... nvk-air-nir mesa-air-runtime) -> out/nvk-build
  in 2:35, warnings 0, release 3.0 sha256 5ff6e5cd, 2322 exports (logs/r24/build-nvk.log). air_to_nir.c compiled as
  src/vulkan/runtime/libvulkan_runtime.a.p/.._.._compiler_air_air_to_nir.c.o (out/nvk-build/mesa/src/compiler/air holds
  air_to_nir.c, meson.build, the ABI header; nothing of it in src/nouveau/vulkan).
- nm -gU: nvmtl_air_to_nir_v1, nvmtl_air_nir_version_v1, _serialize_v1, _deserialize_v1, _clone_v1, _free_v1 all T.
  The NVK before (round 23's, w33/nvk-before) kept for the cards' "before" runs.
- Plugin (w33/plugin-dev-0 = src 9362ea21, dlsym of the five + version in nvmtl_vk.c:1233): w33/cp0.sh -> w33/cp0.txt:
  road 218 pass / 7 skipped, SPIR-V 217 / 8, robust compute 115/115 both, dumps 83 compared, 0 different. Counters
  0/0/0/0 before and after every run. The same as 3.0.49.

## 1. What breaks: the 13 functions with an instance acceleration structure (VFX)
Census (2026-12-01 ~18:20Z), tools/air-nir/rt/run.sh make (VFX.framework's default.metallib, read only):
| function | road before | SPIR-V road (3.0.49 plugin, tree NVK, w28 translator) |
|---|---|---|
| all 13 | refused: "the kernel argument kind air.instance_acceleration_structure" | pipeline made (translator lowers to SPV_KHR_ray_query; NVK's rung-3 software traversal) |
The docs' "refused on both roads" was stale: the SPIR-V road makes all 13 (the CLI metal2vulkan fails 2 whole-module
translations, direct_lighting and ddgi_raytrace; the plugin's per-function path makes them). Card test on the SPIR-V
road: tools/air-nir/rt (rt_card.metal: rt_trace over 2 triangle structures + an instance structure of 3 instances with
user IDs, masks, transforms, a counter-clockwise instance; cull front/back, forced opacity, opacity cull, skip triangles,
accept-any; rt_gated = VFX's shape: helper object, gated intersection function table, payload, phi of two calls;
rt_unused; rt_ptr3): 14/14 PASS against the CPU reference (front face = clockwise seen from the ray, as DXR/Metal).
Port (nvk/air/air_to_nir.c "Ray queries on an instance acceleration structure (round 24)"): meta's role rule
(shadow when the text names an intersection; else KernRole::Other, unbound), bound at its buffer slot (the table's
address = the descriptor's first 8 bytes NVK reads), intersection function tables bound to nothing (only an
intersection's table operand may read them, through phis/selects), air.get_null_intersection_function_table,
air.intersect.<family> as ray_query.rs:1262-1597 (family parse, argument count, result fields, ray_flags, init, proceed
loop confirming triangles, committed type, fields, user ID from table slot 31), reflections AccelerationStructureShadow
and IntersectionFunctionTable as reflect/mod.rs gives them. A guarded vector load of no power-of-two size is read one
volatile component at a time (NAK's predload pass hoists it whole before any split; "Invalid memory load/store size").
Results (NVK w33/nvk-1.dylib): card w33/rtcards.sh a: road 14/14 PASS (road nir), SPIR-V road 14/14, outputs 14
compared, 0 different; NVK before (w33/nvk-0): 13 of 14 on the SPIR-V road (refused), ptr3 on the road.
VFX make (no constants, the plugin's newFunctionWithName:): 10 of 13 pipelines on the road; ddgi_border, ddgi_update,
debug_ddgi stop at _ZL10probe_grid (a function constant the request does not give: they take the road with VFX's
constants). Plugin-form sweep of the 13 (AIRSWEEP_PLUGIN_FC=1): 10 EQUAL reflections, 3 refused (probe_grid).
Plugin set with nvk-1 (w33/cp1.txt): 218/217, robust 115/115, dumps 83 equal. Counters 0/0/0/0 throughout.

## Census (2026-12-01 ~19:10Z)
| what | count | first stop | next stop | (a) copy / (b) emitter |
|---|---|---|---|---|
| instance acceleration structures (VFX) | 13 | road: the argument kind (all 13); SPIR-V road makes all 13 | 10 translate; 3 stop at _ZL10probe_grid (a constant not given) | (a) ray_query.rs, ported |
| MPS cnnConvWinograd_* | 16 | void threadgroup argument with no length (all 16) | with lengths: llvm.agx2.f32matmad4x4 (12), f32matmad8x8 (4) | the default length: (b)-like (the translator's typing reads its native IR after its own text normalizations and inlining: raw 14 uint[2048], pointee half 2 half[512]); matmad (a), ported |
| cache functions asking for the kept answer | 164 (5c probe): named block past the plan 73, vertex_input 39, front_facing 13, buffer use not ported 13, not asked/kernel 7, indirect_buffer 6, gated 8, shared continuation 4, switch bypass 1 | - | - | superseded by Isaac's 18:03Z choice (own analysis) |
| reflections made without constants | 57 | a buffer the translator reflects Unused: passed only to helpers that do not read it, which its text inliner (native/inline.rs lower_resource_object_fields) splices before refine_buffer_access_from_entry | - | port of the inliner's choice not done: not reflected by the frontend (the translator's reflection, exact) |
| desktop asking record (fixed_frag_lpf_cpf) | 1 | (b) construct/relooper | - | decided by own analysis now (part 3) |

## 2. Winograd: what was done
- The census: one first stop for all 16 (a void threadgroup pointer with no length), and a second with lengths
  (AIRSWEEP_TG_LEN=4096, new in airsweep): llvm.agx2.f32matmad4x4.v2f32 (12), .f32matmad8x8.v2f32 (4).
- The translator's default typing (scratch translator w33/xscratch, NULLMOTH_SCRATCH_TG_DUMP): 14 raw (sources Float,
  Half, <2 x float>, <2 x half> through the inlined entry's roots) -> uint[2048] = 8192 B; 2 half_intermediate: pointee
  Half -> half[512] = 1024 B. Not copied: it is the native IR after the translator's own text normalizations and inlining
  (the <2 x half> GEPs on loop pointer phis that LLVM's view keeps rooted at the parameter, the translator's view does not).
- Done instead (plugin + ABI 14): the frontend says why it refused (NVMTL_AIR_NIR_RES_TG_UNSIZED); the pipeline without
  lengths takes the SPIR-V road as before; every threadgroup-memory variant (a dispatch after setThreadgroupMemoryLength:)
  is asked of the road (nvmtl_air_nir_variant_sized), which needs no typing. And llvm.agx2.*matmad* ported
  (matrix.rs:2115-2203) so the 16 translate with lengths.
- Cards: tools/air-nir/rt tgcard (tg_card.metal: tg_mixed float/half helpers = the raw case, tg_half = the typed case),
  w33/tgcards.sh a: variants AIR to NIR with the round's plugin + NVK, SPIR-V road and the 3.0.49 pair both SPIR-V;
  3/3 PASS against the CPU each; outputs equal byte for byte.

## 4. Raster order (design, Windows): tools/vk-interlock/win (interlock_probe_win.c, win_probe.vert/.frag, gen_win_spv.sh,
win_spv.h) and docs/notes/rog-design-windows.md. Built on the Mac (cc, POSIX loader path) and syntax-checked with -D_WIN32;
not run here.

## 3. Kept buffers and reflection (Isaac's 18:03Z choice: own analysis)
- Measured before changing anything (round 23/24 sweeps): keeping every buffer the frontend indexes with data gives 0
  bugs on every list (the translator never keeps one the frontend does not want); debt: cache 119 functions/144 buffers,
  WindowServer 3, its constants 3, CoreAnimation 31, desktop 1 (fixed_frag_lpf_cpf), plugin form 16.
- Code: keep_own = want & ~pre_sure_not (the ported rules' exact "not kept" stay), 32-bit words, no retry.
- Reflection: the 57 -> not reflected (the translator's reflection, exact) via AIR_RF_UNSURE.
- First reflection attempt (AIR_RF_UNSURE -> not reflected -> the plugin made the function with the translator) LOST
  functions: MPSCNNPoolingGradient_generic_batch/_inStateTex_batch, which the translator cannot translate (a texture
  placeholder of a local object), were not made at all. Replaced (nvk-3d, ABI 14 NVMTL_AIR_NIR_RES_REFLECT_ACCESS):
  the frontend still translates and reflects, the result flags the access, and the plugin takes the translator's
  reflection only (nvmtl_translator_reflection = nvmtl_reflect_air_cached), the NIR staying the frontend's. Card
  (w33/refl, rt_test reflect on MPSNeuralNetwork's metallib, 31 of the 57's names, 24 present): final = the SPIR-V
  road's bindings for the 22 both make; the two pooling gradients now made on the road with the translator's
  (Unused) access; 26 "its reflection is the translator's" lines, 0 made with the translator.
- Kept forms: own-kept buffers (not decided by a ported rule) with a store or a 64-bit read go back to the retry
  (air_ssbo_doubt): r_kept, r_kept_mixed, r_kept_guarded (stores/64-bit at the buffer's end) differed with 32-bit words.
  Cards w33/k24cards.sh c (nvk-3c + plugin-dev-3): r_k24a, r_k24b, r_bsearch, r_kept* pass on both roads, dumps 6/6
  equal; with no SPIR-V: r_k24a/b + r_bsearch pass (decided by the frontend), r_kept* ask (expected); the part-2
  pair (nvk-2 + plugin-dev-2) with no SPIR-V: all 6 fail (they asked the translator's module).
- Host tests: test_air_nir_plugin 88 ok (3 checks updated for the round's plugin code), refusal reasons 5 arms,
  switch registry 0 problems.
- Isaac's 18:03Z message (read in the session): (1) reflection: exact with the oracle, a divergence blocks; (2) the diff
  by direction (done: KBUG/KDEBT in sweep.py); (3) the checked limit on the BASE address, once at the entry, clamped to
  the static maximum extent, not per access: NOT done this round (kept buffers are read through NVK's storage-buffer
  descriptors, checked per access, as the coordinator's brief kept it; the frontend's buffers kept by its own analysis
  are the ones indexed with data, whose static maximum extent needs a range analysis of the index the frontend does not
  have yet) -> NEXT; (4) the translator stays in the tree as the test oracle and the safe start (nothing deleted).
- Pointer used as a value into an own-kept buffer no ported rule decided (nvk-3e, 6204a59b): back to the retry too
  (air_vdef -> air_ssbo_doubt); textFragment_watchPreview was a plain refusal with nvk-3d (the one new refusal), now
  asks as in 3.0.49 (the translator's module errs there: "logical null buffer pointer requires explicit lowering";
  neither road makes its pipeline, as before; its reflection is now the translator's, because the frontend's
  reflect-only call refuses it too).

## 3. Final measurement (NVK w33/nvk-3e.dylib = out/nvk-build at 6204a59b; logs/r24/*-end.*)
| list | functions | KBUG | KDEBT (functions/buffers) | asking (p1 = round 23's rules) | DIFF (p1) | TRREFL |
|---|---|---|---|---|---|---|
| cache r5/cache-all.txt | 10,814 (crash 2 as before) | 0 | 97/97 | 1 (164) | 0 (0) | 191 |
| WindowServer r6/ws/all.txt | 211 | 0 | 0 | 0 (5) | 0 | 4 |
| WindowServer constants r6/ws/fc-all.txt | 26 | 0 | 3/3 | 0 (3) | 0 | 0 |
| CoreAnimation r12/b1/ca-fc.txt | 193 | 0 | 4/4 | 0 (31) | 0 | 0 |
| desktop w20/desk-records.txt | 456 | 0 | 1/1 (fixed_frag_lpf_cpf 0x180 vs 0x100) | 0 (1) | 0 | 0 |
| plugin form w26/t1/fc0-plugin.txt | 4,742 | 0 | 8/10 | 2 (37) | 0 (57) | 75 |
- Still asking: textFragment(_watchPreview) (cache + plugin form; translator errs) and custom_mesh_vert (plugin form;
  refused by the road after the retry, as in 3.0.49: a pointer into a kept buffer used as a value).
- Same buffers, another form: debug_light_indices_8/_16_buffer_frag (translator 8/16-bit elements, frontend words; read
  only: the same bytes, NVK checks components against the range rounded up to 4).
- Refused: cache 4853 (4852 + textFragment_watchPreview), plugin form 20 (19 + textFragment): 16 Winograd without
  lengths, 2 transposePair0, custom_mesh_vert, textFragment.
- The desktop's SPIR-V count: 0 functions of the 456 ask the translator (module or reflection); was 1 (fixed_frag).

## End (2026-12-01, 14:56-15:16 -05)
- Full set w33/cp-runs.sh (w33/plugin-dev-end = 6204a59b, out/nvk-build = nvk-3e), logs/r24/cp-end.log, w33/cp-end:
  road 220 pass / 7 skipped, SPIR-V 219 / 8, robust 115/115 both, dumps 85 compared 0 different, fetch 4/4 in all six
  modes and 6 fetch dumps the same, ws marker trio pass, fetch-direct PASS, shared events PASS (nowake exit 1 as
  expected), debug layer 9/9 + vft 3/3 both under the layer with 0 incorrect-binding messages, no-SPIR-V 11 pass + the
  3 expected r_kept* asks, rt cards 14/14 both roads (before: 13 on the SPIR-V road), tg cards 3/3 both, outputs equal.
  Counters 0/0/0/0 before and after every run; WindowServer logged no GPU line.
- Host tests (logs/r24/host-test_air_nir_plugin-end.log): 88 ok; refusal reasons 5 arms; switch registry 0 problems.
- Sweeps: above (logs/r24/*-end.*). p3d (nvk-3d) results kept as logs/r24/*-p3d.* (desk/fcp stopped).

## NEXT
- Isaac's 18:03Z point 3: the checked limit on the base address once at the entry, clamped to the static maximum
  extent (needs a range analysis of the index).
- The translator's default typing of a void threadgroup pointer (MPS Winograd pipelines without lengths).
- The translator's inliner choice for the reflection (191 + 4 + 75 functions take the translator's reflection).
- Debt 113 functions (bounds-checked descriptors where the SPIR-V road reads through the address): the ported rules'
  coverage (front_facing, vertex_input, named blocks past the plan) decides them exactly.
- The 3 still asking (store/64-bit/pointer-as-value forms) and argument buffers indexed with data.
