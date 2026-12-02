# AIR-to-NIR round 27 progress (w36)

Brief: w36/instructions.txt (coordinator's round 27 from Isaac's 2026-12-02 01:21Z message "haz el nuevo paquete para
testearlo"): ONE package, 3.0.52 = round 26 + the MetalAbyss fixes (a423fa94, merged in 99609723), and the checks it
needs. Branch claude/project-thread-gxf7qa, start 5a9b28ca. Counters 0/0/0/0 before and after every GPU program.

## Build
- The package's build at 5a9b28ca (w36/package.sh, w3): NVK warnings 0 (ceiling 0), the release plugin warnings 0, the
  translator none: the MetalAbyss changes build on macOS as merged, no fix. Tree NVK (out/nvk-build, w36/rebuild-lib.sh)
  0 warnings; development plugin 0 warnings. `nm -gU`: the 6 frontend exports T in both NVKs; ABI 15.
- Host tests: the translator's ift_runtime 7 passed (one new); tools/test_link_tables over round 21's entries and a
  rayOracle-shaped module without candidates: compared 9, different 0, declined 2 (the translator refuses them, as in
  round 21); the old translator gives that module 3.0.51's "18 operands, expected 20". test_air_nir_plugin 88 ok,
  refusal reasons 5 arms, switch registry 0 problems.

## Checks on the card (nothing installed)
- The full set (w36/cp-runs.sh = round 26's + "mipmaps"): road 225 pass / 9 skipped, SPIR-V 224 / 10, with the
  experimental switch 225 / 9, robust 118 both, dumps 87 equal: every test's road and outcome as round 26's and the
  dumps byte for byte round 26's; fetch modes, WindowServer marker trio, fetch-direct, shared events, debug layer, vft
  under the layer, no-SPIR-V 14 + the 3 expected asks, reflection card: as round 26. tg cards 5/5 both, same bytes.
- rt cards 16/16 on both roads, the same bytes (round 26's 14 and the new prim-all, prim-any); with round 24's NVK the
  two new ones take the SPIR-V road and pass.
- plugin_run mipmaps: PASS (2D array 4 levels x 3 layers, 3D 4 levels, cube 3 levels x 6 faces); the installed 3.0.51
  fails it at layer 1 level 1 (the sentinel: its levels never written), the MetalAbyss finding.
- The release plugin (the package's, with its NVK and translator): r_k26_release and r_k26_text_release on the SPIR-V
  road, attachments and textFragment_watchPreview's three refusal lines byte for byte 3.0.51's; with
  NVMTL_AIR_NIR_NO_ORACLE=1 it ignores the switch (r_k26 and r_k26_text stay on the SPIR-V road, as round 26).
- Sweeps (w36/sweeps.sh end with the tree's NVK and the package's translator; logs/r27/*-end.*): every summary round
  26's (the cache 10,814: equal 5,959, refused 4,853, crash 2; WindowServer 195 of 211; its constants 26; CoreAnimation
  193; desktop 456; plugin form 4,708 equal, 20 refused, 14 not reflected); bugs 0, no reflection different; the debt by
  group unchanged, 54 functions (56 buffers: cache 44, WindowServer constants 3, CoreAnimation 2, desktop 1, plugin form
  6). No function of the lists has a primitive structure; MetalAbyss's rayOracle (the AIR cache, written by 3.0.51,
  w36/abyss/list.txt) swept alone: equal (made on the road, its reflection the translator's), no buffer kept, debt 0.

## Finding left for a decision
- An intersector without instancing (a primitive structure, 18 operands): both roads read the triangle cull mode, the
  geometry and opacity cull modes and the forced opacity one operand early (translator passes/air_calls/ray_query.rs
  n-10..n-7 and its frontend copy nvk/air/air_to_nir.c nargs-10..nargs-7 are single-level instancing's places, which
  carry one more i1 at the end; meta/intersections.rs argument_count). A back-face cull on rt_prim hits back faces on
  both roads, the same bytes (card case { "prim-cullback", "rt_prim", -1, 0xff, 2, 0, 0, 0, 0 }, not in the tree's
  cases). The defaults are right; MetalAbyss's rayOracle passes zeros there. Fix: the four positions from the family,
  in ray_query.rs and its copy together (outside the files this round could change).

## Package
- 3.0.52 built from the commit that adds these notes (w36/package.sh), signed as 3.0.51 (w36/sign.sh: the AMFIAnchor
  leaf, amfi/signing read only) into w36/signed; its sha256, size and check_package in w36/progress.md. Not installed.
- Not checked before install: MetalAbyss itself (Isaac runs it), WindowServer and the desktop on 3.0.52, the kexts and
  the signed bundle loading at boot.
