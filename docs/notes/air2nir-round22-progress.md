# AIR to NIR, round 22: progress notes

The kept-buffer port's three pieces left after round 21 (RenderBox's gradients, CoreAnimation's `fixed_frag_lpf_cpf`, the
mesh pipeline's generated `m2v_mesh_vs`), each the exact copy of the translator's decision. These notes are the restart
point inside the tree; the round's section of docs/AIR-TO-NIR.md is written at its end.

## Measured at the start (the signed 3.0.45's NVK)
The desktop's 456 records (w20/desk-records.txt): 43 still ask the translator for its kept-buffer answer, 7 decided.
First stops: primitive_gradient 31 and accumulator_gradient 4 at helpers whose switch default is a block of
`unreachable` alone; alpha_effect 1 at "a merge selections share that are not nested"; primitive_image 1 at a disabled
argument read in primitive_distance; fixed_frag_lpf_cpf 1 at a gate the translator does not know; the path vertex
stages 5 at their pointer phis (not one of the pieces).

## Piece 1, part a: a switch's dead default (air_k16_graph)
Apple's compiler gives a switch whose cases cover every value of its selector a default block of `unreachable` alone
(RenderBox's Gradient::color, fold_value, value, primitive_shape). The translator plans it as any switch:
infer_switch_merges and normalize_one_switch_bypass_merge read the live targets only, loopforest's selection_merges
cuts the switch's edge to it (post_idom_cut), and the emitter keeps it as the OpSwitch's default, an OpUnreachable.
Ported as `g->dead` (no successor; the port's post-dominators give it every block, so it constrains nothing), with
the class kept where the readers of post_idom without the cut agree: one predecessor (the switch, as its default, no
case of it), no instruction before it, the switch not lowered to a ladder, every live target dominated by the switch
(find_cross_arm), no loop reaching the switch, and every conditional branch (and a switch not dominating its targets)
with the same post-dominator either way (air_k16_pidom2).

## Piece 1, part b: shared switch-case tails (air_k16_privatize_switch)
Gradient::value's cases leave through a block they share on the way to the return, one case branching past it: the
translator's structured_plan runs privatize_shared_continuations_for_ladder, its switch-case half first
(privatize_switch_case_continuations: find_switch_case_shared_continuations, shared_clone_is_loop_local), which clones
that block for each case but the last; the early case's selection then shares the switch's merge (a nested merge,
synthesized). Ported before the deep-shared half, the clone itself moved out into air_k16_clone_region.
With a and b, every gradient helper passes the planner port; the gradient records now stop at the pointer phis and
selects of sample_stops_binary and Gradient::color.

## Piece 3: m2v_mesh_vs (air_pre_sure_data, air_post_sure_data, air_pre_byte_view_load)
The generated vertex function reads buffer 30 through byte GEPs as i32, float, half and vectors of them, its offsets
from an index read from the same buffer through `select i1 %ok, i32 %idx, i32 0`. The translator makes the buffer raw
(infer_raw_buffer_params: a load of another type than i8 through a byte GEP), the word array struct { uint[] }, and keeps
it: the wrapper's data_dependent follows the OpSelect's operands to the buffer's own OpLoad. Round 12's sure rule now
follows an integer comparison and a select, and accepts loads of 16- and 32-bit components through byte GEPs of the
argument itself (the road reads them from the descriptor component by component, as the raw form reads them out of
its words). The 8 mesh cards take the road with no SPIR-V made; the harness (plugin_run.m) reads a mesh test's own
driver-log lines for the lowered vertex function's SPIR-V and no longer counts the Metal mesh function object (no SPIR-V
of its own, never translated) as made.

## Tests
- r_k22a (a helper's switch with a dead default), r_k22b (Gradient::value's shape): decided by the road, no SPIR-V made,
  the same bytes on both roads; the NVK before each part asks.
- gen_chain.py: dead_* (9 modules: 4 decided, 5 refused), case_bypass_* and case_tails* (6: 5 decided, 1 refused);
  run_chain.sh 185 modules, failed 0.
- gen_byteview.py (run_chain.sh with GEN=gen_byteview.py): 9 modules, 6 decided with the translator's 32-bit words,
  3 refused; the NVK before piece 3 refuses all 9.
- The 8 mesh cards (r_mesh ... r_mesh_fc_ind) with PLUGIN_RUN_NO_SPIRV=1: pass; before piece 3 all 8 fail.

## Piece 1, part c: a raw buffer's cursors in pointer phis and selects (air_k22_*)
RenderBox's gradients walk their stops with byte cursors: Gradient::color's GradientStopsSmall loop (a pointer phi
advancing a byte GEP by a stride the ShaderState decides, a merge phi read as stops), sample_stops_binary's binary
search (a pointer phi taking a select of the left and middle cursors). The translator makes such a buffer raw
(infer_raw_buffer_params: a load of another type than i8 through a byte GEP, propagated over the calls), lowers the
phis and selects to byte offsets (emit_raw_pointer_phi, emit_raw_pointer_select_index) and reads the buffer's words at
those offsets. Ported:
- air_k22_raw_params: the byte-reinterpret rule and its propagation, a sufficient "surely raw";
- air_k22_cursor: the class where emit_raw_pointer_phi is the path the emitter takes (one raw parameter root, no
  dynamic struct index, the earlier handlers declining, a back edge's offset named when its value is emitted, no
  network_pointees entry, uses only as addresses, no pointer made by a load or a cast in the module);
- air_k22_storage_select: Gradient::color_out's select of its Tables' two arrays (record_selected_storage_pointer, its
  buffer left asked);
- the access chains through them (air_k16_chain, air_k22_raw_ids: the raw form's ids), the index walk through an
  integer comparison, a select, extractvalue and insertvalue (the ShaderState field the stride is chosen by);
- a helper with branches called in a selection's header (fold_value in Gradient::color's switch block): the splice's
  continuation takes the header's OpSelectionMerge whole;
- the kept decision (air_k22_kept): an unsized device buffer without a layout, raw, all its uses followed, one of its
  loads surely surviving prune_constant_cfg and DCE with an access chain surely indexed with data (forward_eval's
  Bottom): sample_stops_binary's loop. The frontend keeps such a buffer without a post-pass access of its own.
## Piece 1, part d: switches sharing a merge side by side (accumulator_shape)
Sharers of one merge inside one outermost sharer: unique_selection_merges counts the claims once and synthesizes every
sharer's merge, side by side as nested.
## Tests (c, d)
- r_k22c (not kept: the stops loop, a call in a switch's block, a gated Tables select, sibling switches) and r_k22d
  (kept: the binary search): the road with no SPIR-V made, the same bytes as the SPIR-V road; the NVK before asks.
- gen_cursor.py (run_chain.sh GEN=gen_cursor.py): 13 modules, 8 decided with KSELF SAME (3 kept), 5 refused.
## Left in the gradients
- Records asking buffer 4 (RenderBox's Tables: 31-35 of the 36): the translator does not keep it because its block is a
  structure of fixed arrays (no runtime array). Deciding that needs the block's type as stage_input/mod.rs makes it: the
  parameter not raw by any of infer_raw_buffer_params' rules (a proof of the negative over its whole call component),
  its pointee as ir/pointer_pointees.rs votes it, and no record array (struct_buffer_needs_record_array). Its index is
  data that can pass the arrays' end, so a wrong "not kept" reads unchecked memory: not ported this round.
- alpha_effect (1 record): a helper taking a texture and a sampler, with allocas punning halves into floats and a union
  parameter: those uses are not ported.
- primitive_image (1 record): its disabled noise texture passed to Image::sample (a disabled texture's uses).

## Left (the first condition each stops at)
- Gradients: the byte cursors of sample_stops_binary (the emitter's emit_raw_pointer_phi makes them an offset phi and
  select) and Gradient::color's GradientStopsSmall loop; accumulator_shape and alpha_effect at non-nested shared merges.
- fixed_frag_lpf_cpf: the unknown gate (meta/mod.rs present_gated_buffer_role keeps the role "function_constant"),
  then air.point_coord, then the construction of its entry (1875 blocks with its switches lowered; construct
  selected=1).
