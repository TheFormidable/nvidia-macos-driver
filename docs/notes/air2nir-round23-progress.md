# AIR to NIR, round 23: progress notes

The rest of the kept-buffer port on the desktop (RenderBox's Tables, alpha_effect, primitive_image, the path vertex
stages, CoreAnimation's `fixed_frag_lpf_cpf`), each the exact copy of the translator's decision. These notes are the
restart point inside the tree; the round's section of docs/AIR-TO-NIR.md is written at its end.

## Measured at the start (the signed 3.0.46's NVK)
The desktop's 456 records (w20/desk-records.txt): 13 still ask the translator for its kept-buffer answer. RenderBox's
Tables (buffer 4) in primitive_gradient 4 and accumulator_gradient 1 ("a buffer used, or indexed, in a way not
ported"), alpha_effect 1 (a texture and a sampler passed to a helper), primitive_image 1 (a disabled texture used),
the path vertex stages 5 (pointer phis of a buffer not surely raw), fixed_frag_lpf_cpf 1 (a gate the translator does
not know).

## Piece 1: a block of no runtime array (air_k23_no_rta)
kept_roots keeps only a root whose block holds a runtime array. The block of an entry buffer is stage_input/mod.rs's:
the pointee of the entry's parameter as the emitter types it (param_type_id: the raw block for a raw parameter, else
ir.ptr_pointees: function_param_pointees names called functions' parameters only), a structure being BufWrap::Direct
unless struct_buffer_needs_record_array. Ported for a fragment or vertex stage (no KernMeta: the metadata pointees and
byte, data and function-constant buffers are empty), over the parameter's whole call component (the native IR's view:
every instruction of every defined function): pointer_pointees.rs's votes (the first GEP of the parameter itself, then
the callees' one pointee round by round), raw_buffer.rs's rules (byte reinterpret, acceleration structures, memcpy,
vector loads, more than one GEP source type through its roots, a pointer in a source, call-connected layouts,
propagation), the emitter's own two for the entry (reinterpret_mix_buffer_params empty, cross_member_widening_load_roots
impossible in the class), inline_pointer_select_consumers (no pointer select of the entry passed to a helper). The
class: GEPs of first index 0 reading the type their base points at (no byte GEP), selects of two such GEPs of one type,
loads of a scalar of that type, the parameter itself passed to defined functions; one pointee, a structure (not packed)
without a zero-length array (the emitter's OpTypeRuntimeArray). Checked against the translator's own module on every
record it decides: tools/air-nir/k23_block_check.py (the variable at that binding typed as the port prints it).
Round 12's "surely not" rule (every GEP at the first element) decided a written module's buffer not kept where the
translator makes it raw (a load wider than the member its GEP points at) and keeps it: it now decides only where
air_k23_no_rta types the block (on the sweeps only lightfield_frag rested on it, typed the same).

## Piece 2: textures and samplers passed to helpers (air_k23_handle_aliases)
A helper's parameter every live call passes one texture or sampler argument of the entry: the emitter passes the
handle as it is and inlines the helper, so its image calls are the entry's own.

## Piece 3: a disabled texture (air_k23_null_texture)
meta's variant_absent_texture is bound to ZeroPointer and every sample or read of it is lower_null_texture_result (a
null colour, no image instruction): followed where it is sampled or read, here or in helpers every live call passes it
to; the calls are no data to the kept walks (air_k22_sure), and air_k16_index ports no image call.

## Piece 4: the path vertex stages (air_k22_raw_params, air_k23_raw_induction, air_k22_alive, air_k23_dead)
- raw by infer_raw_buffer_params' sources (more than one GEP source type not a zero wrapper through the roots, a type
  holding a pointer) and its vector-load rule;
- emit_raw_pointer_phi takes a phi of network_pointees where raw_only_induction_phi holds (forward edges emitted raw,
  a back edge's GEP chain, a select recurrence of the phi and a GEP chain of it, phis of such);
- a raw buffer with air.struct_type_info whose first member is a scalar or a structure: the raw block (the raw chains
  [0, word] walk no path of the layout);
- the kept path's survival (air_k22_alive): a branch on forward_eval's Bottom (a stage input too) keeps both
  successors; a branch on a value of known constant keeps the one it picks (air_k23_eval);
- prune_constant_cfg's drop (air_k23_dead): a block no path reaches when each branch whose condition forward_eval
  surely folds (the strict reading: its own folds, resolve_inserted_object's extract of a spliced parameter) takes its
  pick; its instructions are not walked for the not-kept proof (path_exterior_vertex, its state picking the float2
  reading).

## Tests
- cards r_k23a (Tables), r_k23b (texture to a helper), r_k23c (disabled texture), r_k23d (path search, kept): road with
  no SPIR-V made, the same bytes as the SPIR-V road, the NVK before the piece asks.
- gen_tables.py (run_chain.sh GEN=gen_tables.py): 26 modules (Tables shapes and each typing rule's refusal, textures to
  helpers); gen_nulltex.py and gen_path.py (run_fc.sh GEN=): disabled textures, path searches with constant sets.

## Piece 5: fixed_frag_lpf_cpf (measured, the plan)
- the translator: planner rejects the entry (1875 blocks with its switches lowered); construct: selected=1 named=1;
  reloop_nest adopts it (RELOOP_WHY "NEST-ADOPT blocks=2361 after=4086"); kept b8 (asg_77_weights, needs=load:12),
  b7 (gamma LUTs, 131072 bytes, air.struct_type_info two arrays of 32768 halves) not kept, rt=0: "emitted as an
  untyped buffer" (raw) and typed by stage_input's raw-with-layout branch (the layout's own structure: no runtime
  array);
- argument 38 (dest_2, a render target under has_dest_2) and 12 (air.point_coord under has_point_coord): gates the
  static initializer computes through a phi (static_init_int_global_values gives none), meta keeps the role
  "function_constant";
- the construction: native/reloop_nest (mod 650, shape 691, emit 1727, verify 113) on the emitted SPIR-V function,
  relooper.rs 3204 as its fallback, construct_tree (1143 + renest 980) inside the emitter; the port needs the emitted
  function's CFG (switches lowered, literal branches pruned) and the nesting's output (its flow variable and the
  values it moves through Function variables: an OpLoad of one is data to data_dependent).

## Done so far (a529dee8)
Pieces 1-4 committed: the desktop's asking records 13 -> 1 (fixed_frag_lpf_cpf); kept answers different 0 on every
sweep; k23_block_check.py on every record the typing decides (cache 6, WindowServer 2, desktop 6): 0 different.

## Piece 5, measured further
The nesting's input (a scratch translator build dumping the adopted function, never packaged): 2361 blocks, 871 phis,
269 selection merges kept from the emitter, no switch, no call (the helpers spliced); 4086 blocks once nested. Next:
the graph builder in C compared with that dump, then shape.rs, emit.rs (merges, flow variable, demote_phis) and the
kept decision over the constructed form.
