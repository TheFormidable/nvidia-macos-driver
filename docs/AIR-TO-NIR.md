# Metal AIR to NIR, without SPIR-V

The plugin runs a Metal function on NVK by translating its AIR (the LLVM bitcode inside a metallib) to SPIR-V with
the translator (`translator/`), which NVK then turns into NIR and NAK into the GPU's code. `nvk/air` is a second
road that skips SPIR-V: NVK reads the AIR itself and builds the NIR directly, for compute kernels and, since round 4,
vertex and fragment functions.

Phase 1 is the frontend and its tests (on Linux, then on the card). Since phase 2 (round 3, 2026-11-27) the plugin
asks it first for every compute pipeline, and since phase 3 (round 4, the same day) for every render pipeline, and
keeps the SPIR-V road as the fallback (below, "In the plugin" and "Render pipelines"). Since phase 4 (round 5, the same
day) the frontend also gives the function's reflection, and `newFunctionWithName:` leaves the translator out of every
function the frontend translates: its SPIR-V is made only when something needs it ("Functions made without the
translator"). NVMTL_AIR_NIR=0 turns all of it off, and so does the boot argument `nvairnir=0`; WindowServer takes
the road since 3.0.24. "Phases", at the end, says where each phase stands now.

**Where the frontend lives (after 3.0.49).** Mesa's `AGENTS.md` asks AI agents not to change `src/nouveau` (and a
few other drivers' directories). The frontend was written by agents and used to be copied into `src/nouveau/vulkan`;
it now sits beside the other frontends to NIR, in `src/compiler/air`, and is compiled into the Vulkan runtime
(`src/vulkan/runtime`), which `libvulkan_nouveau` links whole, so its exports are there with no line under
`src/nouveau`. It reaches the driver only through Mesa's common runtime: `vk_device` for the handle and its
robustness, and the device's shader ops for the NIR options (`get_nir_options`) and the UBO and SSBO address
formats (`get_spirv_options`), the same answers NVK gives its own SPIR-V road. Its output enters NVK as before,
through `VkPipelineShaderStageNirCreateInfoMESA`, and only NVK's existing lowering consumes it: the frontend emits no
NVIDIA- or NAK-specific intrinsic. On Linux the moved build gives the same NAK output as before for every fixture
(`tools/air-nir/run.sh`: 41 translated, 21 refused, the same instruction and cycle counts). What still needs a change
in NVK or NAK (raster order groups' ordering ticket, for one) is outside this move.

## Pieces

| file | what |
|---|---|
| `nvk/air/air_to_nir.c` | the frontend; in Mesa's tree it is `src/compiler/air`, built into the Vulkan runtime that NVK links whole, so it ends in `libvulkan_nouveau.dylib` |
| `nvk/air/nvmtl_air_nir_abi.h` | the interface between the plugin and NVK: request, result, layout contract |
| `nvk/air/meson.build`, `nvk/mesa-air-runtime.patch` | add the frontend to the build outside `src/nouveau` (`src/compiler/meson.build`, `src/vulkan/runtime/meson.build`); last in the 3.0 chain of `build/build_nvk.sh`, which copies `nvk/air` to `src/compiler/air` |
| `nvk/nvk-air-nir.patch` | the NVMTL engine's driconf entry (`nvk_ssbo_align_4b`) |
| `tools/air-nir/` | `run.sh`, `airtest.c` and two fixtures: the Linux test |
| `tools/air-nir/metal/`, `airrun.c`, `run-mac.sh` | the test on the card (macOS): Metal kernels, run and checked against the CPU |
| `tools/air-nir/airsweep.c`, `sweep.py` | every compute kernel of the plugin's AIR cache through the frontend and NAK, no dispatch |
| `tools/air-nir/kept_facts.py` | round 15: what decided each kept buffer in the translator's modules (`airsweep` `AIRSWEEP_SPV_DIR`), walked as its wrapper's `kept_roots` |
| `plugin/NVMTLAirNir.m` | the plugin's road: the request, the shader cache, the pipeline states, the variants, the log |
| `plugin/nvmtl_air_nir.h` | its pure parts (the switch, the masks, the sizes, the cache entry), tested by `tools/test_air_nir_plugin.c` |
| `plugin/nvmtl_air_nir_abi.h` | a copy of the ABI header (the plugin is built from `plugin/` alone); `tools/test_air_nir_plugin.py` holds the two equal |
| `tools/air-nir/airrun_tests.h` | the tests' grids, inputs and references, shared by `airrun.c` and `plugin_run.m` |
| `tools/air-nir/plugin_run.m`, `plugin-run.sh` | the same tests through the plugin's own compute path, from a build, nothing installed |
| `tools/air-nir/metal-render/`, `render_tests.h` | vertex and fragment pairs through the plugin's own render path (plugin_run), offscreen, checked per pixel |
| `airsweep.c --reflect`, `sweep.py --reflect` | every kernel, vertex and fragment function of AIR files: the frontend's reflection against the translator's (round 5) |

## How it works

- NVK exports `nvmtl_air_to_nir_v1(VkDevice, request, result)` and `nvmtl_air_nir_free_v1(nir)`. The request carries
  the bitcode, the kernel's name, the threadgroup size the pipeline is for, the length of each `[[threadgroup(n)]]`
  argument, the path of an LLVM library and, since version 2, the function's function-constant values (below).
  Both structs start with their size: a version-1 request (176 bytes) and a version-1 result (288 bytes, up to its
  message) are read and written as far as they go. Version 3 (round 3) adds request flags an older NVK ignores:
  `NVMTL_AIR_NIR_TEXT_IR` (the module is LLVM text IR, as the plugin keeps AIR; parsed with `LLVMParseIRInContext`),
  `NVMTL_AIR_NIR_TG_DEFAULT` (a `[[threadgroup(n)]]` argument with no length gets the translator's default, 512
  elements of its type up to 32 KB), `NVMTL_AIR_NIR_UNCHECKED` (the pipeline is made with buffer robustness off, as the
  plugin makes compute pipelines, so the table is addressed as such a pipeline lowers it) and `NVMTL_AIR_NIR_ALIGN4`
  (no device or constant buffer access promises more than 4 bytes: the align guard's build); the result's
  `global_align` (the largest alignment a buffer access promises); and three exports: `nvmtl_air_nir_clone_v1` (the
  shader for another threadgroup size: the translation reads the size only through the shader's workgroup size),
  `nvmtl_air_nir_serialize_v1` and `nvmtl_air_nir_deserialize_v1` (for the plugin's shader cache; only the NVK that
  wrote a blob reads it).
- Version 4 (round 4) reads vertex and fragment functions too: the function is looked for in `!air.kernel`,
  `!air.vertex` and `!air.fragment` (a mesh or object function is refused), and the result says which it was
  (`stage`). New request fields, read with `NVMTL_AIR_NIR_VARYINGS` and a size that reaches them: `varying_count`,
  `varying_keys` and `varying_locations`, the Location each varying takes by its user semantic as the AIR names it
  (`user(x)`, or the compiler's `generated(...)` name for one without; its field name when it has neither). Without the
  flag each varying takes the translator's own Location (fragment inputs in their order, vertex outputs by
  `air.location_index` or their order). New result fields: `stage`, `vertex_inputs` and `vertex_input_kind[32]` (the
  attributes a vertex stage reads, and whether each is float, signed or unsigned, for the plugin to pick its VkFormat as
  it reads a SPIR-V module's), `varyings` (the Locations written or read), `color_outputs`, and `fragment_flags`
  (`NVMTL_AIR_NIR_FS_DEPTH`, `_SAMPLE_MASK`, `_DISCARD`, `_EARLY_TESTS`, `_PER_SAMPLE`). An older NVK refuses a vertex
  or fragment function ("no kernel named"), and an older plugin's version-3 request is read as before.
- Version 5 (round 5): with `NVMTL_AIR_NIR_REFLECT` the result carries the function's reflection (`reflection`, JSON,
  malloc'd, the caller frees it; or `reflection_why`), read from the module once its function constants are in and
  before LLVM's passes, by the translator's rules for each stage (`translator/translator/src/meta`, `reflect`), with the
  translator's keys and values for everything the plugin reads of it: `bindings` (kind, metal_index, descriptor,
  param_index, address_space, declared_size, extent, type_layout, type_name, texture_shape, access as the entry's
  argument attributes and uses refine it, the constexpr samplers' decoded state with their `raw_words`), `varyings`,
  `vertex_attributes`, `local_size` (a kernel's default, the translator's 64x1x1, which its SpecIds default to), and
  `tessellation`, `fragment_sample_positions` and `argument_buffer_fields` (null or empty: the frontend refuses what
  would fill them). Keys no reader of the plugin's takes (footprints, descriptor_layout, render_targets, the function
  constants, the BufferAddressTable binding) are not written. With `NVMTL_AIR_NIR_SAMPLER_STATES` the request carries
  the state of argument samplers (`sampler_state_*`: slot and the two AIR constexpr-sampler words), and a sampler given
  there with pixel coordinates is sampled as a constexpr one with that state is (the plugin's VkSampler of a
  pixel-coordinate MTLSamplerDescriptor is normalized with the same filter and address modes). NVK exports
  `nvmtl_air_nir_version_v1` (5): the plugin uses neither flag with an NVK that does not (an older one ignores both).
- A render stage's contract, the plugin's render layout: set 0 holds the vertex stage's resources, set 1
  (`NVMTL_AIR_NIR_FRAGMENT_SET`) the fragment stage's, each with the same bands as a kernel's (the table at 640,
  textures at 32 + n, samplers at 160 + n, storage textures at 480 + n), and no push constants are read. A
  `[[stage_in]]` attribute `[[attribute(n)]]` is the vertex input at Location n, as the vertex descriptor binds it;
  builtins are Vulkan's (VertexIndex, InstanceIndex, BaseVertex, BaseInstance, Position, PointSize, ClipDistance,
  Layer, ViewportIndex, FragCoord, FrontFacing, PointCoord, SampleId, SampleMask, FragDepth), read through system-value
  variables as spirv_to_nir declares them, so NVK lowers them as it lowers the SPIR-V road's. Every varying travels as
  32-bit components (a half as a float, a narrow integer or a bool as a 32-bit integer, flat): the two stages agree
  because both come from this frontend.
- NVK links no LLVM (it is built with `-Dllvm=disabled`). The frontend opens the library the request names (the
  plugin's `air-runtime/libLLVM.dylib`, which already reads AIR) once per process and uses its C API to parse the
  bitcode, inline every function the kernel calls (each is marked `alwaysinline` first: Apple's compiler builds with
  `optsize`, whose inlining threshold leaves calls behind) and run SROA, and walk the kernel.
- It builds NIR with `nir_builder` in NVK's own copy of the compiler and returns the `nir_shader`. The caller creates
  the pipeline with it in `VkPipelineShaderStageNirCreateInfoMESA` (module `VK_NULL_HANDLE`, `pName` "main"), which
  Mesa's pipeline code already accepts: it clones the shader, hashes it for the cache and compiles it as it would
  one from SPIR-V.
- The result reads its buffers and grid as the translator's kernels do, so the plugin binds both the same way: set 0
  binding 640 is the buffer-address table (a dynamic uniform buffer, or a storage buffer with
  `NVMTL_AIR_NIR_TABLE_SSBO`), one 64-bit GPU address per `[[buffer(n)]]`, and 48 bytes of push constants hold
  `threads_per_grid`, `thread_base`, `threadgroup_base` and `threadgroups_per_grid` (bit 31 set: an indirect
  dispatch, read the group count).
- The CFG goes in unstructured (`nir_goto`/`nir_goto_if`, LLVM's blocks in breadth-first order) and
  `nir_lower_goto_ifs` structures it; phis become local variables that `nir_lower_vars_to_ssa` folds back.
- Structures and arrays held as values (`insertvalue`, `extractvalue`, and loads, stores, phis and selects of them)
  are trees of their elements, each its own value.
- Textures and samplers use the bands of set 0 the plugin's set layout has and the translator's kernels bind
  (`translator/translator/docs/REFLECTION.md`, `binding_type` in `plugin/nvmtl_vk.c`): a texture that is read or
  sampled is a sampled image at binding `32 + n` (a `texture_buffer` a uniform texel buffer) and is read with
  `txf`/`txl`/`txd`/`tg4`; a texture with `access::write` or `read_write` is a storage image at `480 + n` declared
  without a format, as the plugin tells the translator to declare them (`nvmtl_translate_set_caps` bits 0 and 1),
  read and written with image loads and stores (a `texture_buffer` a storage texel buffer); an argument sampler is
  `160 + n`; each constexpr sampler takes the slot the translator's reflection gives it (`add_static_samplers`: the
  first sampler slot no `[[sampler(n)]]` argument takes, in the order of their `__air_sampler_state` names) and is
  listed in the result with its two AIR state words, for the plugin to bind as it binds the translator's
  `StaticSampler` entries. The result's masks name every texture, storage-texture, texel-buffer and sampler binding
  the kernel reads.
- Function constants (`NVMTL_AIR_NIR_FC_VALUES`, request version 2): the values the function was made with, keyed by
  `[[function_constant(index)]]` with a payload of the constant's size, as the plugin hands them to the translator's
  `nvmtl_translate_fc`. Each given `MTL_FC_INIT_n` global becomes a constant, `air.is_function_constant_defined` a
  constant (false for one the request leaves out), and the module's static initializer (`air.static_init`) is run
  by a small evaluator, so the globals it fills (the constants' copies, the `...Defined` flags,
  `__metal_implicit_fc_pred_*`) become the constants it leaves; SCCP, instsimplify, simplifycfg and ADCE then fold
  what they decide. A kernel that still reads a constant the request does not give is refused, naming it (the
  translator reads it as 0); without the flag a kernel that reads any function constant is refused. An argument
  that exists only under a function constant that is false is not bound.
- Memory: device and constant pointers are 64-bit addresses (`load_global`, `store_global`, `global_atomic`);
  threadgroup pointers are offsets into shared memory, the arguments first in index order and the kernel's static
  variables after them; `alloca`s LLVM could not remove are fixed slots of scratch memory; constant tables
  (address-space-2 globals with a value) go into the shader's constant data.

## What it translates

Compute kernels with: buffer arguments in address spaces 1 and 2 (and OpenCL's `air.constant`; since round 6 also one
whose metadata names no address space, the GL-to-Metal compiler's, by its pointer type as the translator reads it), threadgroup
arguments, the thread and grid builtins (positions, indices, sizes, SIMD-group index and width; OpenCL's
`get_global_id` family); integer and float arithmetic, comparisons, `select`, casts, `air.convert.*`, vectors of 1
to 4, 8 and 16 components, odd integer widths SROA leaves (`i24`, `i48`: kept zero-extended in the next width);
branches, `switch`, loops and phis; loads and stores of every kind of memory, `memcpy`/`memset` of a fixed length;
threadgroup and SIMD-group barriers and fences; device and threadgroup atomics (add, sub, min, max, and, or, xor,
exchange, compare-exchange, load, store; float add on device memory); most of Metal's math library
(`air.[fast_]<fn>`) and the matching LLVM intrinsics; SIMD-group and quad functions (`simd_sum` and the other
reductions, prefix sums, shuffles, broadcast, ballot, all, any) on the warp of 32; structures and arrays held as
values; function constants with their values; textures (`texture1d`/`2d`/`2d_array`/`3d`/`cube`/`cube_array`,
`texture_buffer`, `depth2d`/`depth2d_array`/`depthcube`) read at a level, sampled at a level or with gradients,
gathered, compared (`depth2d`), written and read-written (storage), fenced, and their sizes and level counts;
argument and constexpr samplers. Since round 6: `texture2d_ms`/`texture2d_ms_array` read by sample (a texel fetch of
that sample) with their sizes and `get_num_samples`; a sample of an integer texture (through a sampler whose state is
known, constexpr or given by the request, the translator's nearest fetch: `floor(coord * size) + offset` at the level
truncated, by each axis's address mode, zero outside with `clamp_to_zero`, the layer clamped; through an argument
sampler, the hardware's sample, as the translator's); `pack`/`unpack` of `unorm4x8`, `snorm4x8`, `unorm2x16`,
`snorm2x16` and `half2x16` (to float or half) and `[fast_]ldexp` of floats, NIR's ops for the GLSL.std.450 ones the
translator lowers them to.

Vertex and fragment functions (round 4): `[[stage_in]]` attributes of one Location (float, half, and 8-, 16- and
32-bit integer scalars and vectors), `[[vertex_id]]`, `[[instance_id]]`, `[[base_vertex]]`, `[[base_instance]]`;
outputs `[[position]]`, `[[point_size]]`, `[[clip_distance]]`, `[[render_target_array_index]]`,
`[[viewport_array_index]]` and user varyings of one Location with their interpolation (`center` / `centroid` /
`sample`, `perspective` / `no_perspective` / `flat`; integers flat); fragment inputs `[[position]]`,
`[[front_facing]]`, `[[point_coord]]`, `[[sample_id]]`, `[[sample_mask]]`, `[[render_target_array_index]]`; outputs
`[[color(n)]]` (n < 8, a literal or since round 5 an expression of function constants, and the old form without the
index operand) of float, half, signed and unsigned types, `[[depth(any|greater|less)]]` (with that depth
layout) and `[[sample_mask]]`; since round 5 an output that exists only under a function constant (the request's values
say whether it does; one whose constant is false is written nowhere, as the translator drops it), and since round 6 a
stage input that does (a vertex attribute or a fragment input; one whose constant is false declares nothing and reads
as zeros where the same constant folds its uses away); `discard_fragment` (a demote, as the translator's), `[[early_fragment_tests]]`, sampling
at the level the derivatives give (with a bias), `dfdx`, `dfdy`, `fwidth`; buffers, textures, samplers and function
constants as in a kernel, the SIMD-group builtins.

Where NAK has no instruction for a NIR operation and does not ask NIR to lower it (`[u|i][r]hadd`, `fisnormal`),
the frontend writes the expansion itself: a NIR opcode that reaches NAK unsupported is a compiler panic and a failed
pipeline, not a refusal.

Everything else is refused with a message, never guessed (`result.message`, status `NVMTL_AIR_NIR_UNSUPPORTED`):
imageblocks (round 10: by kind, below), ray tracing, function constants read without their values, function pointers and
recursive calls, doubles, run-time-sized `alloca`s, a `select` or phi between two kinds of memory, mesh and object
functions; of vertex and fragment functions: an isoline patch, and any metadata after a function's arguments other than
`early_fragment_tests` and a post-tessellation function's `air.patch` (post-tessellation vertex functions take the road
since round 10, as their tessellation evaluation stage), a stage input or output of more than one Location (a matrix, an array, a
nested structure), a stage input or output under a function constant the request gives no value for, `[[color(n)]]` inputs (framebuffer
fetch) without `NVMTL_AIR_NIR_COLOR_INPUTS` (round 8) and of 16- or 8-bit integers, `[[stencil]]` outputs (stencil export), a
raster order group on anything but a `[[color(n)]]` input, a texture or a buffer (on those since round 10 it is bound as
the translator binds it, without interlock; dual-source outputs, `[[color(0), index(1)]]`, take the road since round 10),
`[[primitive_id]]`, `[[barycentric_coord]]`, the amplification builtins and any other builtin not listed above,
threadgroup arguments, a varying the request gives no Location; and of textures: `array_ref<...>` (MPS's, passed through
objects in thread memory), and of `array<texture2d<T>, N>` (round 8) a written element or a `texture_buffer` element
chosen at run time, multisampled depth textures and written multisampled ones, a written cube or depth texture and a texel read of a cube
(the translator goes through a 2D-array view of them), a gradient sample or a cube sample of an integer texture through a
sampler known here (the translator's nearest fetch has neither), a bias in a kernel, a minimum-LOD clamp on a nearest
fetch, a gather, a comparison, a pixel-coordinate or a bicubic sample (since round 10 any other is applied as the
translator applies it), an offset known only at run time, a write or a storage read at a
level other than 0, `get_null_texture` (round 10: the translator's placeholder binding is not reproduced; and, since round 5, a texture or sampler handle used as a plain value:
a `ptrtoint` and a compare, a select or a phi of two handles that known branches do not decide (round 8), which Apple's compiler writes for a null-texture test; the
frontend read such a handle's missing value and crashed, below), and samplers with pixel coordinates (constexpr, or an
argument one whose state the request gives) other than nearest with a clamp and linear 2D `clamp_to_edge`, and with
min/max reduction (the translator emulates the first; bicubic samples, pixel and normalized, take the road since round
10 as the translator emulates them); `pack`/`unpack` of `srgb`, `rgb10a2`,
`rg11b10f`, `rgb9e5` and `rgb565`.

An argument sampler's state is not known when the function is translated: the frontend treats it as one with
normalized coordinates, as a sampler the plugin creates from a normalized `MTLSamplerState` is. A dispatch or draw
bound with a pixel-coordinate sampler makes a variant whose request carries the bound state (version 5, round 5), as
the translator takes it through `with_runtime_sampler`.

Math functions compiled without fast math (`-fno-fast-math`) are translated to the same hardware approximations as
the fast ones (`MUFU`): within the bounds `airrun` checks for the arguments it uses, not Metal's ulp limits for
precise math (a `sin` of a large argument is the main difference).

## Testing it on Linux

`tools/air-nir/run.sh` runs the frontend and NAK on the host build of this NVK on Mesa's nouveau drm-shim as an
RTX 5050 (shader model 120), as `tools/nak-corpus` does. With no arguments it takes its two fixtures and every kernel
among the translator's LLVM fixtures. On 2026-11-27: 62 files, 48 compiled to SM120 code and 14 refused (12 are the
ray-tracing fixtures, which use acceleration structures or argument buffers or hold several kernels; one calls through
a function pointer; one selects between a constant table and a buffer), none failed. The drm-shim does not run the code: this checks that the NIR is valid and compiles, not what it computes. The card round below changed the frontend and has not been measured on Linux again; `sweep.py` on the Mac, over the
same fixtures one kernel at a time, gives 49 pipelines and 20 refusals (`pick_fc` is now among them: it reads a
function constant) and one file LLVM 21 does not parse.

## Testing on the card (macOS)

`tools/air-nir/run-mac.sh NVK.dylib [TEST...]` compiles the kernels in `tools/air-nir/metal` with Apple's Metal
compiler (`xcrun -sdk macosx metal -c`; `fmath_precise` with `-fno-fast-math`), builds `airrun.c` and runs it on the
NVK library named: a build of this tree (`build/build_nvk.sh`'s out dir), opened directly as an ICD, never the
installed one and never in WindowServer. For each test it translates the kernel through `nvmtl_air_to_nir_v1`, creates
the pipeline with the plugin's layout, fills host-visible buffers bound by their device addresses through the table at
binding 640, dispatches whole threadgroups (at most 64K threads, buffers of at most 16 MB), waits at most 2 s and
compares every output with a reference computed on the CPU (exact for integers, within stated bounds for the GPU's
transcendental approximations). It reads NVRM's fault counters (`debug.nvrm_xid_count`, `nvrm_chan_recovered`,
`nvrm_chan_gave_up`, `nvrm_chan_dropped`) around every dispatch and stops all GPU work if one rises.
`AIRRUN_CORRUPT=1` tests the checks themselves: a result with a byte changed in every buffer must fail each test.
Textures are made as the plugin makes them (`nvmtl_vk_image_create_typed`: optimal tiling; transfer, sampled, storage
when written and colour-attachment usage; a cube image cube-compatible) and bound as it binds them (sampled images in
`SHADER_READ_ONLY_OPTIMAL`, storage images in `GENERAL`, texel buffers as buffer views), uploaded before the dispatch
and copied back after it when written. Each test's set layout is built from the result's masks with the plugin's
descriptor types, and its constexpr samplers from the result's state words as the plugin builds them from the
translator's `StaticSampler` state, so a binding the masks leave out fails the test.

Round 2 (2026-11-27) added function constants and textures:

| test | what | tolerance |
|---|---|---|
| fc_kernel_a, fc_kernel_b | bool, float, int (a switch), uint with a default, a buffer under a bool; two value sets | exact |
| fc_kernel_c, fc_kernel_none | a set that leaves out a constant a live path reads; no values | must be refused |
| fc_texture, fc_texture_none | a texture index from a function constant, and `sincos`; without values | read exact, sincos 2e-5 |
| tex_read | rgba8 at two levels, r8, rgba16f into half, r32f, r32ui | exact |
| tex_write | rgba8, r32f, rgba16f written; r32ui read and written | rgba8 1 LSB, r32f 1e-4, rgba16f 1e-3 relative |
| tex_array3d | 2D-array and 3D reads; 3D and 2D-array writes | exact |
| tex_sample | nearest/clamp, linear/repeat at levels 0 and 1, a constexpr linear sampler (slot 2), gather | nearest and gather exact, linear 1/128 |
| tex_cube | a cube by direction and a 2D array by layer, nearest | exact |
| tex_query | width/height at a level, levels, array size, depth, a storage texture's and a texture_buffer's size | exact |
| tex_buffer | texture_buffer read (uniform texel buffer) and written (storage texel buffer) | exact |
| tex_depth | depth2d sample, sample_compare through a constexpr compare sampler (slot 1), read | exact |
| tex_fence | a read_write texture written, fenced and read again | exact |
| tex_pixel | constexpr pixel samplers: nearest clamp_to_edge and clamp_to_zero, linear clamp_to_edge, at centres, edges and outside | nearest exact, linear 1/128 |
| tex_pixel_array | a nearest pixel sampler on a 2D array, and `uniform<T>` | exact |
| tex_offset | an offset known only at run time, a constant offset, a gather with an offset | exact |

Linear filtering is compared within 1/128: NVIDIA's filter weights have 8 bits. On the RTX 5050 all 47 tests (the 29
of round 1 and these 18) pass, three runs in a row, `AIRRUN_CORRUPT=1` makes every one of them fail, and the counters
stayed at 0.

On 2026-11-27, RTX 5050, the installed plugin's `air-runtime/libLLVM.dylib` (LLVM 21.1.8), all 29 tests of round 1
pass and the counters stayed at 0: float math (fast and precise), integer operations, conversions with half, loops with
phis and early exits, switches, threadgroup reductions and arguments, device and threadgroup atomics with
compare-exchange, atomic float add, constant tables, structs with `float3` and `packed_float3`, a `float4x4` in a
constant buffer, vectors and swizzles, thread-private arrays, pointer selects and pointer loops, 64-bit integers, 2D
and 3D grids (direct, indirect, with a base), SIMD-group builtins and functions, char and short buffers, structures
held as values, and one kernel the frontend must refuse (it reads a function constant). The run found two bugs that
the Linux test could not: `any()` of a bool vector was translated as `all()`, and `hadd`/`rhadd` made NAK panic.

`tools/air-nir/sweep.py` runs `airsweep.c` over AIR files (the plugin's cache keeps text IR,
`~/Library/Caches/nvmtl/aircache/*.ll`): every compute kernel through the frontend and pipeline creation, nothing
dispatched, refusals counted by reason. After round 2, of the same 8273 kernels 3481 give a pipeline, none fails in
NAK and none crashes; 4555 are refused because they read function constants and the cache holds no values for them
(of the 3718 that read none, 3481 compile); the 13 function-constant sets the plugin recorded on this Mac
(`spvcache/.fcwarm.v1`: 11 of them VideoToolbox's and MPS's texture kernels) all compile with their values. The rest:
61 texture arrays (`array_ref<texture...>`), 38 integer textures sampled, 33 imageblocks, 21 argument buffers
(`air.indirect_buffer`), 17 `stage_in`, 11 multisampled textures, 9 written cube textures, 9 `air.is_null_texture`, 7
linear pixel-coordinate samples other than 2D clamp_to_edge, 4 `gather_depth`, 4 `thread_index_in_quadgroup`.

The round-1 sweep, for comparison: of the 8273 compute kernels in this Mac's cache on 2026-11-27 (most of them
Apple's own: MPS, Espresso), 699 give a pipeline, none fails in NAK and none crashes; the rest are refused: 6953 for
textures and samplers, 550 because they read function constants, and 71 for imageblocks, `stage_in`, argument
buffers, visible function tables, `air.is_uniform` and two pack functions. The sweep found that a kernel reading a
function constant compiled as if it were 0: Apple's compiler copies each constant (an externally initialized
`MTL_FC_INIT_` global) into an `addrspace(2)` global that is not constant, in the module's static initializer, and
the frontend took that global's initializer as its value. Such kernels are refused now.

## In the plugin (round 3)

`newComputePipelineStateWithFunction:` (and every descriptor and options variant, which end there) asks
`plugin/NVMTLAirNir.m` first. The request carries the function's AIR as the plugin keeps it (text IR), its
function-constant values (`f->_fc`, all of them, `NVMTL_AIR_NIR_FC_VALUES`), the threadgroup size the translator's module
defaults to (its SpecId defaults, as the SPIR-V road's creation-time pipeline is compiled for; 1x1x1 when it has none),
and the flags above. The pipeline is created from the NIR with the pipeline layout every compute pipeline has (both
stage sets and the heap, 48 bytes of push constants: the SPIR-V road's, so the dispatch binds what it binds for any
kernel), and its descriptor masks come from the result: the table (binding 640), each sampled texture (32 + n) and
sampler slot (160 + n), the storage textures (480 + n, up to the highest), and which of them are texel buffers. The
constexpr samplers are bound by the plugin's existing path, from the translator's reflection: the road is taken only
when the result puts them at exactly the slots that reflection names (the slots are compared, not the state words).

The SPIR-V road, exactly as before, takes:
- a kernel the frontend refuses, with the frontend's reason, among them an incomplete function-constant set (the
  frontend refuses a kernel that still reads a constant the set does not give; the translator reads it as 0);
- a kernel NVK will not make a pipeline of, and one whose constexpr samplers would not sit where reflection binds them;
- a kernel whose AIR is the translator's own rewrite (a mesh or object stage's kernel, a tile function's, a kernel
  with a stage-in layout), one a replacement module is configured for (`NVMTL_BDA_PROBE_FILE`), and one the
  application profile edits;
- a dispatch that binds a pixel-coordinate argument sampler: its variant is the translator's, as before (the request
  carries no sampler state yet);
- a dispatch of a threadgroup size the road does not run (over the device's per-dimension limit, which the SPIR-V road
  linearizes): the kernel's SPIR-V twin, made the first time;
- every kernel with `NVMTL_AIR_NIR=0`, in WindowServer, and with an NVK that has no frontend (an older one) or that the
  plugin did not open directly (through the loader, its `VkDevice` is not NVK's own). The exports are looked up with
  `dlsym` from the NVK the plugin opened, all five or none.

Variants: a threadgroup-size variant of a kernel on the road is a copy of its NIR with the size changed
(`nvmtl_compute_variant`; the creation-time size is kept as the first variant); a threadgroup-memory variant
(`setThreadgroupMemoryLength:`) is translated again with the lengths; and when the kernel's buffer accesses promise more
than 4 bytes, the align guard watches all of its buffers, and a dispatch with one bound at an address the promise does
not hold runs a build translated again with `NVMTL_AIR_NIR_ALIGN4` (the SPIR-V road's SAFE module).

Cache: the result and the serialized NIR are an entry of the plugin's shader cache (the spvcache folder, stage `nir1`,
named and swept by the translator's build tag as every entry there), keyed like the function-constant SPIR-V entries
(the AIR's digest, the entry, the constants) and by the threadgroup size, the threadgroup-memory lengths, the request's
flags and the identity of the NVK (its Mach-O UUID) and of the LLVM library. A refusal is an entry too, so a process
does not ask the frontend about it again. NVK's own pipeline cache keeps the compiled binary, as for the SPIR-V road.

The function still gets its SPIR-V when it is made (newFunctionWithName: translates, as before): the fallback, the
reflection, the hazard model and the binding of constexpr samplers and argument-buffer resources read it. So in phase 2
the road adds the frontend's work to the translator's rather than replacing it; phase 4 is where the translation would
be left out for the kernels the road takes.

The log (the plugin's log file; a release plugin writes it only for a process with `NVMTL_PROCESS_ENV=1`):
`compute: AIR to NIR ON ...` or `... off (<why>)` once per process, also in the system log;
`air-nir: kernel <name>: AIR to NIR (<ms>, translated | its NIR from the shader cache)` the first time a function takes
the road; `air-nir: kernel <name> stays on the SPIR-V road: <reason>` once per function that falls back;
`compute roads in <process>: AIR to NIR <n> pipeline(s) and <n> variant(s), SPIR-V <n> pipeline(s) and <n> variant(s);
<n> took the SPIR-V road after AIR to NIR said no` at every power of two of their sum, also in the system log.

### Tested through the plugin (round 3)

`tools/air-nir/plugin-run.sh NVMTLDriver NVK.dylib OUTDIR [TEST...]` runs the tests of `tools/air-nir/metal` through the
plugin's own compute path without installing anything: a development build of the plugin (`build/build_plugin_dev.sh`)
in a bundle folder of its own (the installed bundle's air-runtime and translator linked in, read only) is opened in a
normal process and its `NVMTLDevice` made over the NVAccel service, as the card programs of `tools/` do with a selected
driver; it opens the NVK named. Each test makes its library from a metallib, its function (with its constants), its
pipeline state (the road it took is read from the pipeline state), its buffers, textures and samplers through Metal,
dispatches through a compute encoder (indirectly for `grid2d_indirect`), copies written textures back and checks the
outputs against the CPU's reference (`airrun_tests.h`, shared with `airrun.c`). Then the same dispatch 21 more times in
one command buffer, on copies of its buffers in video memory, timed by the plugin's per-dispatch timestamp queries
(`NVMTL_DISPATCH_TIME`). Caches go to OUTDIR (empty at each run, or an earlier run's with `PLUGIN_RUN_CACHE`), Mesa's
disk cache is off, every command buffer is waited for at most 2 s and NVRM's four fault counters are read around every
test. `grid2d_base` is not run (Metal has no dispatch base).

On the RTX 5050 (2026-11-27, NVK of this tree, the installed plugin's air-runtime and translator):
- AIR to NIR first: the 42 tests that dispatch all take the road and pass; the four the frontend must refuse
  (`fc_refuse`, `fc_kernel_c`, `fc_kernel_none`, `fc_texture_none`) take the SPIR-V road, with the reason in the log;
  `tg_arg`'s threadgroup-memory variant takes the road too. With `PLUGIN_RUN_CORRUPT=1` all 42 fail. Two runs with
  empty caches and one with the caches of the first (every shader on the road then came from the cache) gave the same;
  the counters stayed at 0.
- `NVMTL_AIR_NIR=0`: every pipeline on the SPIR-V road; 38 of the 42 pass. `fmath` and `fmath_precise` (an `fma`
  1.3e-6 off, the check allows 1e-6), `math_lib` (one value 1e-4 off) and `tex_offset` (a sample with an offset
  known only at run time) fail the checks these tests were written with for the frontend; the plugin of the commit
  before this round gives exactly the same four failures, with the same values.
- Pipeline creation, first pair of runs, empty caches (41 kernels, the first pipeline of the process left out: it pays for NVK and NAK
  starting, 43 ms on the road and 54 ms on the SPIR-V road): on the road (frontend and NAK) median 2.2 ms, max 10.2 ms;
  on the SPIR-V road (the translator at newFunctionWithName, then the address lowering and NAK) median 6.9 ms
  (translator 4.5, pipeline 2.6), max 28.0 ms. With the caches of that run: 1.6 ms (max 10.3) and 2.6 ms (max 21.7).
- GPU time of the dispatch, second pair of runs (median of 21, each kernel's own grid of at most 64K threads, so mostly
  the launch): the median over kernels is 7.9 us on the road and 9.5 us on the SPIR-V road (the longest single time,
  `dev_atomics` apart, 22.6 and 33.1 us). Of the 41 kernels timed (`grid2d_indirect`'s indirect dispatch is not), 38 are more than 2% faster on the
  road, `tex_write` and `tex_fence` within 2%, and `dev_atomics` (contended atomics on few addresses) slower: 657
  against 629 us, max 1036 and 985. The first pair gave the same per kernel to a few percent, except for a stretch of consecutive tests that took about twice as long in one run than in the other,
  on either road (the GPU's clock changing during a run, not the code).

## Render pipelines in the plugin (round 4)

`newRenderPipelineStateWithDescriptor:` (and every variant that ends there) asks the road first, after it has made what
the SPIR-V road needs anyway (the linked stages, the colour and depth formats, the blend state, the vertex input, the
multiview variants), and before the SPIR-V road's varying link and pipeline: both stages go through the frontend
(`nvmtl_air_nir_render_pipeline`, `plugin/NVMTLAirNir.m`) and the pipeline is made from their NIR
(`nvmtl_vk_pipeline_create_nir`, `plugin/nvmtl_vk.c`) with the SPIR-V road's pipeline layout (set 0 the vertex
stage's, set 1 the fragment stage's, set 2 the heap, the fragment stage's push range of the sample positions when the
device has them), render pass, vertex input and fixed and dynamic state (`nvmtl_graphics_pipeline_make`, now one
function both roads call), so a draw binds what it binds for any pipeline. The descriptor masks of each stage come from
its result, the vertex attributes' VkFormats from the component kinds the vertex result names. Each stage's request
carries its AIR text, its function-constant values and its varyings: the Locations the translator's reflection gives
them, a fragment input's moved onto the vertex output of the same name by the same remap the SPIR-V road applies to
its fragment module (`nvmtl_varying_remap`, which `nvmtl_varying_link` now calls too), so both roads link a pipeline
the same way. A render stage is translated with the device's robustness (render pipelines keep robustBufferAccess) and
with `NVMTL_AIR_NIR_ALIGN4`, since the SPIR-V road builds every render module whose accesses promise more than 4 bytes
SAFE. Its constexpr samplers are bound from the translator's reflection, as the SPIR-V road's are: the road is taken
only when the result puts them at the slots reflection names (and the state words are compared and logged).

The whole pipeline takes the SPIR-V road, exactly as before, when:
- either stage is refused (the reason names the stage and the frontend's message), or is not the function the
  descriptor names it as;
- it has no fragment function (the SPIR-V road's empty one stands in), or a stage has no AIR (the pixel-sampler and
  other variants made from SPIR-V);
- it needs one of the SPIR-V road's rewrites of render stages: an A8 colour attachment, vertex amplification,
  tessellation, the GL uniform buffer, framebuffer fetch (`[[color(n)]]` reads, A8 remaps and fetch copies), stencil
  export (emulated), programmable sample positions, a stage-in rewrite (`_spirvOnly`), an application-profile edit of
  either stage, `NVMTL_BDA_PROBE_FILE`;
- NVK will not make the pipeline of the two NIR shaders;
- the road is off (`NVMTL_AIR_NIR=0`, WindowServer, an NVK without the frontend).
The reason is logged once per pipeline (`air-nir: pipeline <vertex> / <fragment> stays on the SPIR-V road: <why>`), the
road taken once per pipeline (`air-nir: pipeline <vertex> / <fragment>: AIR to NIR (<ms>, translated | both stages'
NIR from the shader cache)`), and the counts at every power of two of their sum, apart from the compute counts:
`render roads in <process>: AIR to NIR <n> pipeline(s), SPIR-V <n> pipeline(s); <n> took the SPIR-V road after AIR to
NIR said no`. The pipeline state's `_road` is 1 on the road.

Cache: each stage is its own `nir1` entry, keyed as a kernel's (`abi` 4) and by its stage, its varyings (semantic to
Location) and, for the vertex stage, the vertex descriptor (the translation does not read it: a later change that does
cannot then read a stale entry). NVK's pipeline cache keeps the compiled binaries.

### Tested through the plugin (round 4)

`plugin-run.sh` now also builds the vertex and fragment pairs of `tools/air-nir/metal-render` and runs them through the
plugin's render path (`render_tests.h`, `TEST` names one, `render` all of them, `compute` all the kernels): each pair's
pipeline from its descriptor, one draw into offscreen targets of 64x64 (at most four colour attachments and a depth
attachment), the targets read back and compared per pixel with the CPU's reference; pixels within 1.5 pixels of an
edge of a primitive that does not cover the whole target are not compared. Then passes of 1 and of 22 draws, three of
each, for the GPU time of a draw: (median of 22 - median of 1) / 21, from each command buffer's GPU interval (the
plugin's timestamps around it; it has none per draw). `render.tsv` in the run's folder has the results.

| test | what | tolerance |
|---|---|---|
| r_stage_in | stage_in from a vertex descriptor: float2, float3, float4, uchar4 normalized, half2, uchar4 (integer), at buffer 2 | 1e-4 |
| r_instanced | vertex_id, instance_id, base_instance: 8 instances from base instance 2, vertices from 3, corners from a buffer | exact |
| r_link | four varyings with user semantics, declared in another order in the fragment stage (the link moves them) | 1e-4 |
| r_interp | perspective, no_perspective and flat varyings on a triangle whose vertices have w 1, 2 and 4 | 2e-3; flat exact (the first vertex's) |
| r_texture | an argument sampler (nearest) and a constexpr sampler (linear), at the level the derivatives give | nearest 1e-6, linear 1/128 |
| r_discard | discard_fragment on a checkerboard, [[position]] in the fragment stage | 1e-6 |
| r_depth | [[depth(any)]] into a Depth32Float attachment (less, write), read back; [[position]].z and .w | 1e-6 |
| r_mrt | two colour attachments, rgba8 and r32float | rgba8 1 LSB, r32float 1e-4 relative |
| r_front | [[front_facing]] with culling off: a clockwise and a counter-clockwise triangle | exact |
| r_points | [[point_size]] 8 and [[point_coord]] with a point draw | 1e-5 |
| r_fc | function constants (bool, float, int) in the fragment function | 1e-6 |
| r_buffers | a fragment reading a constant palette, a device index buffer and a constant count through the table | exact |
| r_clip | [[clip_distance]]: the part of the target where it is negative is clipped | 1e-4 |
| r_primid | [[primitive_id]], which the frontend refuses: must take the SPIR-V road, and draw right there | exact |

On the RTX 5050 (2026-11-27, NVK of this tree, the installed plugin's air-runtime and translator), two runs of every
test (46 compute, `align_misaligned`, 14 render) on each road, one with the caches of the first and one with
`PLUGIN_RUN_CORRUPT=1`; the fault counters stayed at 0 throughout:
- AIR to NIR first: the 13 render pairs take the road and pass, `r_primid` takes the SPIR-V road (`fragment rq_fs:
  the fragment argument kind air.primitive_id`) and passes; the compute tests are as in round 3 (42 on the road and
  passing, the four that must be refused on the SPIR-V road); `align_misaligned` passes (below). With the caches of
  the first run every render pipeline's two stages came from the shader cache, with the same results. With
  `PLUGIN_RUN_CORRUPT=1` every test that dispatches or draws fails.
- `NVMTL_AIR_NIR=0`: all 14 render pairs pass on the SPIR-V road; the compute tests as in round 3 (38 of 42, the same
  four failures); `align_misaligned` fails (below).
- Pipeline creation of the 13 render pairs on the road, the two runs: median 2.7 and 2.8 ms (max 4.0 and 4.5); on the
  SPIR-V road 2.8 and 2.7 ms (max 3.9 and 3.7), which is NVK's and NAK's work only: the translator ran when the
  functions were made, on either road (both functions: median 3.5 ms). With the caches: 1.9 ms (max 2.9). Compute, as
  in round 3: 2.2 ms on the road, 2.5 ms on the SPIR-V road plus 4.5 ms of translator at `newFunctionWithName:`.
- GPU time of a draw (64x64 targets, so mostly the draw's fixed cost): the same on both roads, median 0.13 us, except
  `r_texture`: 0.36 us on the road, 0.52 to 0.58 us on the SPIR-V road.

Leftovers of round 3:
- The align guard through the plugin (`align_misaligned`, `metal/align_guard.metal`): a kernel whose float4 accesses
  promise 16 bytes, dispatched with its buffers at offsets 0 and 0, then 4 and 8. On the road the first runs the
  kernel's own build, the second the frontend's `NVMTL_AIR_NIR_ALIGN4` build (the log says `align guard: buffer 0 bound
  at GPU address ... is not 16-aligned - this kernel now runs its SAFE module`), and both results are exact. On the
  SPIR-V road the misaligned dispatch writes nothing where it should (its float4 accesses go to the address rounded
  down: element 0 reads 0) and no SAFE module is made: the plugin of the commit before round 3 gives the same, so the
  SPIR-V road's guard does not see this kernel's promise. Not changed here.
- The constexpr samplers' state words: for the round-2 kernels that have them (`tex_sample` slot 2, `tex_depth` slot 1,
  `tex_pixel` slots 0 to 2, `tex_pixel_array` slot 0) and `r_texture`'s fragment stage (slot 1), the frontend's words
  are the translator's reflection's (`raw_words`) exactly. The plugin now logs the comparison once per function.

## Functions made without the translator (round 5, phase 4)

`newFunctionWithName:` and its function-constant variants (`constantValues:`, the completion-handler and descriptor
forms, which end there) ask the frontend first (`nvmtl_air_nir_lazy`, `plugin/NVMTLAirNir.m`): the function is translated
with `NVMTL_AIR_NIR_REFLECT` as its pipeline will ask (a kernel at its reflection's default size, 64x1x1, with the flags
and threadgroup-memory lengths `nvmtl_air_nir_make` uses, so its NIR is stored where the pipeline looks it up; a vertex
or fragment function with its own Locations), and when the frontend translates it and gives its reflection, the
function is made with that reflection (`_nrefl`, also `_refl`, which every reader of the reflection takes) and no
SPIR-V (`_spirvLazy`). The translator then runs only the first time something needs SPIR-V of the function
(`nvmtl_function_spirv`, which makes it exactly as `newFunctionWithName:` would have: `nvmtlEntrySpirv`, or
`nvmtl_translate_with_fc_cached` with the constants): a pipeline the frontend refuses or NVK will not make, a render
pipeline that needs a rewrite of the SPIR-V road's (A8, multiview, tessellation, the GL uniform buffer, framebuffer
fetch, stencil export, programmable sample positions), a variant the road does not make, a dual-source blend check,
`NVMTL_BDA_PROBE_FILE`. A function the frontend refuses or does not reflect is made as before, and so is every function
with `NVMTL_AIR_NIR=0`, in WindowServer, with an application profile (it edits SPIR-V), in the check run, and OpenCL's
(by-value `air.constant` arguments and `__entry_` wrappers, which stay deferred to `newFunctionWithPluginData`). The
frontend's reflection is kept in the shader cache (stage `nrf1`, keyed by the AIR, the entry, the constants, the stage
and the identity of NVK and LLVM; a function it does not take is an entry too). The plugin logs once per process, at
exit, `functions in <process>: <n> made without the translator (<ms> of the frontend), <k> of them translated later
(<ms> of the translator)` (also in the system log), and in its log file the function each time one is translated later
and why.

What the plugin read of the SPIR-V of every function before, and where it comes from now for a function made without
the translator: the reflection (arguments, varyings, vertex attributes, constexpr samplers, embedded resources) from
the frontend's; the kernel's default threadgroup size (`nvmtl_cvar_seed_size` of the SPIR-V's SpecId defaults) from the
reflection's `local_size`; the hazard model's writes and the GL uniform check from the reflection, as before; the
binding masks from the frontend's result, as on the road before; the tessellation, framebuffer-fetch and stencil-export
checks of the render road are not made (the frontend refuses a post-tessellation vertex function, `[[color(n)]]` inputs
and `[[stencil]]`); the multiview check, the A8 variant and the SPIR-V road translate first. The SPIR-V FNV hash the
per-kernel profile rows and the fault-context records carry is 0 for a function made without the translator (their AIR
key is there as before).

The check run (`NVMTL_AIR_NIR_REFL_CHECK=1`, development plugins only): every function is made as before, and the
plugin log compares the frontend's reflection of it with the translator's, key by key (the frontend's keys; the
bindings as a set, the translator's BufferAddressTable left out), and its default size with its SPIR-V's.

Argument samplers with pixel coordinates (step 3): the dispatch's or draw's bound pixel-coordinate samplers (the
translator's state names `NVMTLSamplerState` keeps) become the AIR state words in the request (`nvmtl_air_nir_sampler_words`),
so that variant is the frontend's: a compute variant is translated with them (and the align guard's build of it too), a
render variant's two stages are copies of the pipeline's that carry them and take only the road (`_roadOnly`); when the
road does not make it, the translator's variant is made as before. A sampler whose state the words cannot hold
(`MirrorClampToEdge`) keeps the translator's variant.

### Tested (round 5)

- Reflection: `NVMTL_AIR_NIR_REFL_CHECK=1` through `plugin-run.sh` over all 61 tests: the frontend's reflection equals
  the translator's for all 70 functions it translates (43 kernels with their function-constant sets, 14 vertex and 13
  fragment functions; the default size equals the SPIR-V's for every kernel); the frontend refuses the other five (four
  that must be refused, and `r_primid`'s fragment). `sweep.py --reflect` over the plugin's AIR cache (22,689 files, 10,814
  kernel, vertex and fragment functions, no function-constant values; 32 minutes; with the frontend as it was before
  its outputs under function constants and colour indices from them, which the next sentence but one covers): the
  frontend translates 5,001 (3,481
  kernels, 488 vertex and 1,032 fragment functions) and its reflection equals the translator's for every one of them, by
  every key it gives; it gives one for every function it translates; it refuses 5,811 (most read function constants the
  cache holds no values for; then buffer arguments whose metadata names no address space (475: the parameter's pointer type says it), post-tessellation vertex functions,
  argument indices from function constants, texture arrays, framebuffer fetch); two the translator's reflection did not
  finish (below). With function-constant values (all 0, and all 1), the 36 functions of the cache with the output and
  colour-index forms of the last item of this list that the frontend now translates compare equal too.
- The sweep found that the frontend crashed (SIGSEGV) on two SceneKit fragment functions of the cache: a null-texture
  test written as `ptrtoint` of a texture handle, whose NIR value it read though a handle has none. On 3.0.21 any
  process making a render pipeline with such a fragment would crash in `newRenderPipelineStateWithDescriptor:`; such
  uses are refused now (`air_vdef`), and those pipelines take the SPIR-V road.
- The translator's reflection (`nvmtl_reflect`, 3.0.21's) did not return in 20 minutes on the two copies of MPS's
  `cnnConvArrayGeneralA14` in the cache (38 MB of text IR each; it loops in `lower_air_text`'s
  `inline_and_forward_object_fields`); the frontend refuses them in 8 s (an argument index from function constants it is
  not given). A function on the road no longer asks the translator's reflection; `airsweep` now ends a function after 60 s
  (a CRASH with signal 14) and the sweep goes on.
- Through the plugin, on the RTX 5050, the NVK of this tree and the installed plugin's air-runtime and translator (two
  runs on each road, one with the caches of the first and one with `PLUGIN_RUN_CORRUPT=1`; the fault counters stayed at 0):
  all 47 compute tests (the 46 of round 4 and `tex_argpixel`), `align_misaligned` and the 16 render pairs (the 14 of round
  4, `r_argpixel` and `r_fcout`) pass on the road, the five the frontend must refuse taking the SPIR-V road, and 75
  functions are made without the translator, one of which is translated later (`r_primid`'s vertex function, whose
  pipeline takes the SPIR-V road). With `NVMTL_AIR_NIR=0` the same five tests as in round 4 fail (`fmath`,
  `fmath_precise`, `math_lib`, `tex_offset`, `align_misaligned`: old, not the road's), and the new three pass. With
  `PLUGIN_RUN_CORRUPT=1` every test that dispatches or draws fails.
- The plugin and an NVK of another version (a release plugin loads only the installed NVK, so the package's release
  plugin ran on the installed 3.0.21 NVK): a version-4 NVK ignores `NVMTL_AIR_NIR_REFLECT` and
  `NVMTL_AIR_NIR_SAMPLER_STATES`, and sampling a pixel-coordinate sampler as a normalized one gave wrong results
  (`tex_argpixel`, `r_argpixel` failed). NVK now exports `nvmtl_air_nir_version_v1` (5); with an NVK without it the
  plugin makes every function with the translator and keeps pixel-sampler variants on the SPIR-V road, and says so in
  the road's line. The development plugin with the 3.0.21 NVK: those tests pass, their variants on the SPIR-V road.

| test | what | tolerance |
|---|---|---|
| tex_argpixel | argument samplers bound with pixel coordinates: nearest clamp_to_edge, nearest clamp_to_zero, linear clamp_to_edge | nearest exact, linear 1/128 |
| r_argpixel | a fragment sampling through argument samplers with pixel coordinates, nearest and linear | nearest 1e-6, linear 1/128 |
| r_fcout | vertex outputs under function constants (one true, one false), `[[color(fc + 1)]]` | 1e-4 |

  The variants of `tex_argpixel` and `r_argpixel` are made on the road (`compute pixel sampler variant built: tex_argpixel
  (AIR to NIR)`, `render pixel sampler variant built on the AIR-to-NIR road`).
- The time saved (function creation plus pipeline creation, the first of each kind in the process left out; runs 1 and 2):

| | AIR to NIR | NVMTL_AIR_NIR=0 |
|---|---|---|
| compute, 42 kernels: newFunctionWithName: | median 0.67 / 0.68 ms, max 1.33 / 1.33 | median 4.56 / 4.56 ms (the translator), max 10.91 / 10.91 |
| compute: pipeline | median 1.53 / 1.53 ms, max 10.47 / 9.46 | median 2.59 / 2.49 ms, max 22.32 / 21.75 |
| compute: both | median 2.24 / 2.22 ms, max 11.11 / 10.15, all 124 / 115 ms | median 6.89 / 6.90 ms, max 28.54 / 27.98, all 335 / 332 ms |
| render, 14 pairs: both newFunctionWithName: | median 0.77 / 0.80 ms, max 1.60 / 1.61 | median 3.48 / 3.49 ms, max 6.74 / 5.55 |
| render: pipeline | median 1.98 / 2.08 ms, max 2.60 / 2.38 | median 2.94 / 2.82 ms, max 3.64 / 3.83 |
| render: both | median 2.84 / 2.91 ms, max 3.67 / 3.71, all 40 / 40 ms | median 6.61 / 6.65 ms, max 9.96 / 8.67, all 91 / 90 ms |

  So a kernel is made in a third of the time and a render pipeline in less than half (4.6 and 3.6 ms saved per test,
  the median of the differences). With the caches of the first run: 1.83 ms (compute) and 2.09 ms (render), the
  frontend's work 8.8 ms in all for the 75 functions (40.9 ms without its caches). (The runs of the package's code; an
  earlier pair, before the version check below, gave the same to 0.1 ms.)
- Three refusals real processes met since the 3.0.21 boot are gone (the plugin cached 33 refusals then): an output
  that exists only under a function constant (`the vertex output air.function_constant (float)`, 10 of them), a colour
  output whose index is an expression of function constants or has no index operand (`colour output 0 has malformed
  metadata`, 4), and the text IR of a linked function that defined a constexpr sampler's global twice (`redefinition of
  global '@__air_sampler_state'`, 4): the translator's linker appended a dependency module's global even when the output
  already defined it with the very same line; it no longer does (`append_dependency_module`, a unit test), which changes
  nothing the translator reads, and a global defined again with another line is kept as before. The cached refusals
  hold only the message, not the function or its constants, so they cannot be run again; over the functions of the AIR
  cache with the first two forms, each with all its function constants 0 and all 1: 3.0.21's frontend translates none
  of 170, this one 36, whose reflections equal the translator's; the rest are refused for other reasons (argument
  buffers, stage inputs under a function constant, framebuffer fetch, `unpack`). Framebuffer fetch (`the fragment
  argument kind air.render_target`, 15) stays refused.

## The refusals real functions hit next (round 6)

Round 6 took the refusals the round-5 sweep of the AIR cache counted most and the 3.0.22 boot's processes met, each
with the translator's ABI (its handling read first, the bindings unchanged):

- **A buffer whose metadata names no `air.address_space`** (475 functions of the cache, nearly all `__main` of the
  GL-to-Metal compiler, Minecraft's among them): the parameter's pointer type gives the address space, as the
  translator reads `addrspace(N)` off the define line (`meta::function_param_pointer_address_spaces`); an address
  space 0 pointer stays refused. The reflection already read it so.
- **A stage input that exists only under a function constant** (a vertex attribute or a fragment input, 71 of the
  cache): the request's values say whether it exists, as for outputs (round 5); one whose constant is false declares
  no variable and reads as zeros, which the same constant folds away. Without the constant's value it stays refused.
- **A sample of an integer texture** (48): through a sampler whose state is known here (constexpr, or given by the
  request) the translator's nearest fetch (`images/sample.rs`, `fetch_coord.rs`): `floor(coord * size) + offset`
  per axis at the level truncated (0 for a bias or the derivatives' level), each axis by its address mode (repeat as
  `SMod`, mirrored repeat over twice the size, the clamps to the edge), zero outside where the mode clamps to zero
  (`clamp_to_zero`, or `clamp_to_border` with a transparent black border), the layer clamped to the last one; through
  an argument sampler the hardware's sample, as the translator's `OpImageSampleExplicitLod`. A gradient sample of one
  stays refused, as the translator refuses it, and so does a cube through a known sampler.
- **Multisampled textures** (`texture2d_ms`, `texture2d_ms_array`, 1 at boot, 33 in the cache): a read by sample is a
  texel fetch of that sample (`txf_ms`), `get_width`/`get_height` a size query without a level, `get_num_samples` the
  sample count. A multisampled depth texture stays refused.
- **`pack`/`unpack`** of `unorm4x8`, `snorm4x8`, `unorm2x16`, `snorm2x16` and `half2x16` (8 at boot), to float or half,
  are NIR's `pack_*`/`unpack_*` ops, what `spirv_to_nir` makes of the GLSL.std.450 instructions the translator lowers
  them to (`dispatch_texture.rs packed_format`); **`[fast_]ldexp`** of a float scalar or vector (2 at boot) NIR's
  `ldexp`, a scalar exponent of a vector splatted (`lower_fast_ldexp`).
- **A global defined twice** (`redefinition of global '@__air_sampler_state'`, 4 at boot): the text came with the
  global twice, its second definition without `, align 8` (the line the refusal quotes), so round 5's fix in the
  translator's linker (the very same line) did not catch it; the state is the one the visible functions `glow_v1` and
  `glassHighlight_v1` of the AIR cache each define, so it is a fragment linked with them; the text as the plugin hands it over is not on disk (the AIR cache keeps
  each module alone). The frontend now drops a later definition with the same type and initializer (the lines equal
  once a trailing `, align N` is set aside) before LLVM parses the text, and refuses one that differs, naming it.
  `airsweep` hands the text of a file this LLVM will not parse to the frontend when its list line names the kernel
  (`TEXTOK` / `TEXTREFUSED`).

Two things the sweep found on the way, both in the reflection: a constexpr sampler state of one `i64` (an older
module's) gave its first word's low half as the frontend's LOD bias (LLVM's aggregate element of a scalar is the scalar),
where the translator reads a second word of 0 (4 functions); and where a function-constant gate is a predicate the
static initializer computes, the frontend (which runs the initializer with LLVM, `is_function_constant_defined` true for
a given constant) and the translator's text evaluation of it (`meta::globals`, which takes `is_function_constant_defined`
as false and every block in text order) can disagree on which outputs exist. The frontend gives no reflection there
(`not reflected`: the plugin asks the translator) when the initializer calls `is_function_constant_defined` of a given
constant or branches; its translation keeps its own reading.

Still refused, next: arrays of textures (`array<texture2d<T>, N>` and `array_ref<...>`, 61 in the cache: the translator
binds one descriptor array at 32 + n with count N, `TextureArray`, which the plugin's set-0 layout for the road does
not declare, and the 56 `array_ref` ones, MPS histograms, pass the array through C++ objects in thread memory); argument
buffers (102); a texture call through a phi of two texture handles (42 of the GL-to-Metal `__main`s); framebuffer fetch,
post-tessellation vertex functions and imageblocks.

### Tested (round 6)

- Through the plugin (`r6/final-runs.sh`: two runs on each road, one with the caches of the first, one with
  `PLUGIN_RUN_CORRUPT=1`; the fault counters stayed at 0): on the road all 50 compute tests (round 5's 47, `tex_intsample`,
  `pack`, `tex_ms`), `align_misaligned` and the 18 render pairs (round 5's 16, `r_nospace`, `r_fcin`) pass, 69 in all,
  the five the frontend must refuse taking the SPIR-V road; 81 functions are made without the translator. With
  `NVMTL_AIR_NIR=0` the same five tests as in rounds 4 and 5 fail and the new five pass. With `PLUGIN_RUN_CORRUPT=1`
  every test that dispatches or draws fails.

| test | what | tolerance |
|---|---|---|
| tex_intsample | a `texture2d<uint>` sampled through constexpr samplers (repeat, mirrored repeat, clamp_to_zero, clamp_to_edge at level 1) and an argument sampler | exact |
| pack | `unpack_*` of the five formats to float and half, `pack_float_to_*` of four, `ldexp` of a vector and a scalar | unorm/snorm 1e-6, half 1e-3, ldexp exact, packs 1 LSB |
| tex_ms | a 4-sample `texture2d_ms<float>` (cleared by a render pass, `plugin_run` only) read by sample, its size and sample count | 1/255 |
| r_nospace | `r_buffers` with `air.address_space` taken out of every buffer's metadata (`plugin-run.sh` makes it) | exact |
| r_fcin | a vertex attribute and a fragment input under a true function constant, another pair under a false one | 1e-4 |

- `airsweep` on a constexpr-sampler kernel whose text defines `@__air_sampler_state` twice: the same definition (once
  without `, align 8`) translates as the original does; a differing one is refused (`the text defines the global
  @__air_sampler_state twice, differently`).
- `sweep.py --reflect` over the AIR cache (round 5's list, 21,196 files): 10,814 kernel, vertex and fragment functions without function-constant
  values (7 minutes): the frontend translates 5,517 (round 5: 5,001; 3,539 kernels, 684 vertex and 1,294 fragment
  functions) and its reflection equals the translator's for every one of them by every key it gives (different 0, not
  reflected 0); it refuses 5,295 (5,811); two are the MPS modules whose translator reflection does not finish (the 60 s
  alarm, as in round 5). Refused, the first ten: a function constant read without its value 4,025, an argument index
  from one 570, post-tessellation vertex functions 223, `array_ref` texture arrays 56, framebuffer fetch 56, fragment
  argument buffers 44, a texture call through a phi of two handles 42, vertex argument buffers 37, a stage input under
  a function constant without its value 37, imageblocks 33. Of the 475 buffers without an address space 431 translate.
  With function-constant values (each function's constants all 0, and all 1): the 71 functions with a stage input
  under a constant give 14 equal and 8 not reflected (initializer-computed gates), the other 120 variants refused for
  other reasons (`viewport_array_index` read in a fragment 74, framebuffer fetch 28, argument buffers 14, amplification
  4); round 5's 170 output and colour-index variants give 46 equal (round 5: 36) and 16 not reflected.
- WindowServer (data for its decision; the road stays off there): its own caches (`<user cache>/WindowServer/nvmtl`)
  are readable only by `_windowserver`, but its functions are on disk: SkyLight's `SkyLightShaders.air64.metallib` (31
  functions: `SimpleVertex`, `SimpleTextureFragment`, `UberResampleLanczosFragmentBGRA` and the other names its log
  shows) and QuartzCore's `default.metallib` (180 AIR modules). Their modules taken out of the metallibs and run through
  the frontend in a normal process (translation, reflection against the translator's, compute pipelines; no dispatch,
  WindowServer not touched): of 211 functions without function-constant values, 166
  translate and their reflection equals the translator's (120 fragment, 39 vertex, 7 kernels); 45 are refused:
  imageblocks 16, framebuffer fetch 11, a function constant read without its value 6, a stage input (5) or an output (2)
  under a constant without its value, linear pixel-coordinate samples other than 2D `clamp_to_edge` 5. SkyLight's
  alone: 18 of 31 (`SimpleVertex` and `SimpleTextureFragment` among them; `UberResampleLanczosFragmentBGRA` reads a
  function constant). The 7 kernels make their compute pipelines; the 17 other kernels are refused (16 imageblock). With
  each module's constants all 0 and all 1 (the 13 modules that read constants, 26 variants): 10 equal, 8 not reflected
  (initializer-computed gates), 8 refused (framebuffer fetch 6, pixel-coordinate linear 2). The vertex and fragment
  functions were translated and reflected one by one; their pipelines need the pairs and descriptors WindowServer
  makes, which are not on disk.

## Terminal's GPU fault, the per-process fallback and WindowServer (round 7)

**The fault.** On 3.0.21 to 3.0.23 every Terminal launch faulted the GPU (Xid 31) 40 to 70 ms after its fourth render
pipeline was made, rebuilt its channel three times and lost the device, and its window stopped drawing. Of its eight
pipelines one took the road: QuartzCore's `buffer_image_blit_vert_lpf` / `buffer_image_blit_frag_lpf` (its two `nir1`
shader-cache entries were born in Terminal's first launch of the build and touched by every later one; no other process
of the boot made that pipeline on the road). The fragment reads one byte of a device buffer at
`int(min(floor(uv.x), x_max) + offset + min(floor(uv.y), y_max) * bpr)`. NVK's frontend lowered `air.convert.s.i32.f.f32`
to a bare `f2i32`, and NAK's F2I gives `0x80000000` for a NaN, so a NaN index read 2 GiB below the buffer; Metal, and
the translator's every `OpConvertFToS`/`OpConvertFToU` (`translator/src/passes/finalize.rs`
`metal_nan_to_zero_conversions`), give 0. The same pipeline with no NaN in its inputs drew right on the road
(`r_rleblit`, `r_qcblit` with QuartzCore's own AIR, an R8 target, managed buffers, a warm cache): its NIR in the harness
is byte for byte the NIR Terminal cached. `conv_edge` (a NaN converted: `0x80000000` on the old road, 0 on the SPIR-V
road) and `r_rleblit_nan` (the blit with a NaN offset: on the 3.0.23 NVK one Xid 31 and one channel rebuild in the
harness, as in Terminal) reproduce it; both pass on both roads now.

**The translator's Metal rewrites, and the frontend's match of each** (the coordinator's audit; translator file, then
the frontend's place in `nvk/air/air_to_nir.c`):

| rewrite in the translator | the frontend before | now | test |
|---|---|---|---|
| a NaN converted to an integer is 0 (`finalize.rs:288` `metal_nan_to_zero_conversions`) | `f2i`/`f2u`: F2I's `0x80000000` | fixed: `air_f2int` (every `air.convert` from a float, `fptosi`, `fptoui`) | conv_edge, r_rleblit_nan |
| `OpIsNan`, `OpIsInf` keep NaN and infinities (spirv_to_nir's `nir_fp_preserve_nan`) | `x != x` under fast math, which NIR may fold to false | fixed: `air_fisnan`, `isinf` and `isfinite` with NaN and infinities kept | conv_edge |
| precise `fmin`/`fmax`/`min`/`max`/`clamp`/`fmin3`/`fmax3`/`fmedian3`, `llvm.minnum`/`maxnum` are NMin/NMax/NClamp (`passes/air_calls/bfloat_glsl.rs:217` `nan_aware_if_precise`); `fast_` ones FMin/FMax/FClamp | fast-math `fmin`/`fmax` for both | fixed: `air_fminmax` keeps NaN for the precise ones and infinities for both, as spirv_to_nir does | minmax_nan (passed before too: NIR did not fold these cases) |
| `round` is Metal's: truncation, plus one toward the sign when the remainder reaches a half (`float_imageblock.rs:942` `lower_metal_round`) | `sign(x) * floor(abs(x) + 0.5)`: 0.49999997 rounded to 1, 2^23 + 1 to 2^23 + 2 | fixed: `air_metal_round` | round_edge |
| `pow` has C's special values (`rawbyte_unary.rs:465` `lower_metal_pow`) | `fpow`: NaN for every negative base | fixed: `air_metal_pow` (`powr` stays `fpow`) | pow_edge |
| a float narrowed to a half is NoContraction (`finalize.rs:351` `exact_narrowing_float_conversions`) | `f2f16_rtne` under fast math | fixed: `air_f2f16` is exact | narrow_exact (passed before too) |
| a buffer of a runtime array indexed with data stays a descriptor, bounds-checked for graphics with robustBufferAccess (`wrapper/src/buffer_addresses.rs:203` `kept_roots`) | read through its address: past its end an MMU fault | fixed: such a vertex or fragment function is refused, `air_refuse_unchecked_indexing` (compute is not bounds-checked on either road) | r_oob |
| `fmod` is `x - y * trunc(x / y)` (`float_imageblock.rs:384`) | `frem`, the same definition | matched | fmath (round 3) |
| `sdiv`/`srem`/`udiv`/`urem`, shifts: one SPIR-V instruction each (`native/emitter/body/mod.rs:45`), spirv_to_nir's `idiv`/`irem`/`udiv`/`umod`/`ishl` | the same NIR operations | matched | imath (round 3) |
| `air.compile.denorms_disable` sets `denorm_flush_to_zero_f32` (`lib.rs:169`), which nothing emits | no float-control mode | matched (neither road flushes) | - |
| `saturate` is NClamp/FClamp(x, 0, 1) (`float_imageblock.rs` `saturate`) | `fsat` | matched in value (NaN gives 0 on both) | fmath |
| `sinpi`/`cospi`/`tanpi`, `exp10`/`log10`, `fast_tanh`, `ldexp`, half functions in float (`lower_metal_pi_scaled_sin_cos`, `lower_fast_tanh`, `lower_fast_ldexp`, `half_glsl_op`) | the frontend's own formulas | differ in precision only (no defined edge value at stake); left | fmath, math_lib |

**The per-process fallback** (`plugin/NVMTLAirNir.m` `nvmtl_air_nir_gpu_fault`, called from `plugin/nvmtl_vk.c`
`nvmtl_vk_note_dropped` and `nvmtl_vk_note_loss`): a channel rebuild that drops a command buffer, or a device lost, in a
process that made any pipeline or variant on the road turns the road off there for good (`nvmtl_air_nir_on` answers 0
from then on). New pipelines and variants take the SPIR-V road; a render pipeline of the road draws as its SPIR-V twin
from its next bind (`nvmtl_air_nir_render_bound`, the twin made once from its descriptor), a compute pipeline of the road
dispatches as its twin (`nvmtl_air_nir_for_size`); pipelines already in command buffers keep theirs. The process name
goes on `airnir-off-<build>.txt` in the plugin's shader-cache folder (the build: a digest of this plugin's and this NVK's
identity; another build's list is removed when a process opens the folder), and a process on it starts on the SPIR-V
road (`compute and render pipelines: AIR to NIR off in <process> (the process faulted the GPU on the road before ...)`).
Said once in the system log: `AIR to NIR off in <process> from now on: a GPU fault (...) after N pipeline(s) ...`. To
see the list: `ls ~/Library/Caches/nvmtl/spvcache/airnir-off-*` (a sandboxed app's is in its container's Caches).

**WindowServer** takes the road since 3.0.24, with the per-process fallback and a crash marker
(`nvmtl_air_nir_ws_arm`): `airnir-ws-<build>.marker` in its own cache folder (`<user cache>/WindowServer/nvmtl/spvcache`)
is written before its first pipeline on the road and removed after 60 s on the road without a GPU fault; a WindowServer
start that finds it (the one before died in its first minute) puts WindowServer on the fallback list, so that start and
the rest of the driver build stay on the SPIR-V road. `NVK_FAULT_INJECT=ws:<seconds>:<process>` (a development plugin
only; NVK takes no mode `ws`) runs that logic in a normal process.

### Tested (round 7)

- Through the plugin (`r7/final-runs.sh`: two runs on each road, one with the caches of the first, one with
  `PLUGIN_RUN_CORRUPT=1`, then the marker and fallback tests; QuartzCore's two blit functions given with
  `PLUGIN_RUN_EXTRA_AIR`): on the road 81 pass, `grid2d_base` skipped as before (round 6's 69, the five edge tests and
  seven render pairs); eight take the SPIR-V road as they must: the four function-constant refusals, `r_primid`,
  `r_oob`, and `r_buffers` and `r_nospace`, whose fragments index their palette with data (`pal[idx[i] & 15]`), so the
  bounds rule sends them where the palette stays a checked descriptor. 97 functions are made without the translator.
  With `NVMTL_AIR_NIR=0` the same five tests as in rounds 4 to 6 fail (`fmath`, `fmath_precise`, `math_lib`,
  `tex_offset`, `align_misaligned`) and the new ones pass. With `PLUGIN_RUN_CORRUPT=1` every test that dispatches or
  draws fails. The fault counters moved only for the one fault injected on purpose (`fallback`: one channel rebuild,
  `chan_recovered` and `chan_dropped` +1, `xid_count` and `chan_gave_up` unchanged); WindowServer logged no GPU error.
- Before the fix, with the installed 3.0.23 NVK under the development plugin: `conv_edge` (NaN converted to
  `0x80000000`), `round_edge` (0.49999997 rounded to 1) and `pow_edge` (`pow(-2, 3)` NaN) fail, and `r_rleblit_nan`
  faults the GPU once (Xid 31, one channel rebuild, as in Terminal); after it all pass on both roads.
- `fallback` (`NVK_FAULT_INJECT=mmu:6:plugin_run`, set by `plugin_run`): the blit and `conv_edge` made on the road; the
  sixth flush faults and is dropped; the plugin says the road is off, the blit then draws right as its SPIR-V twin,
  `conv_edge` dispatches right as its twin, a new pipeline takes the SPIR-V road, and the list names `plugin_run`.
  `fallback_next` (a second process with those caches): the road is off from the start because the list names it.
- `ws_marker`, `ws_marker_crash`, `ws_marker_next` (`NVK_FAULT_INJECT=ws:2:plugin_run`): the marker is set before the
  first pipeline on the road and cleared after a clean 2 s; a process that ends with it set leaves it; the next start
  finds it, stays on the SPIR-V road, puts itself on the list and removes the marker.
- Host: `tools/test_air_nir_plugin.py` (53: the list's and the marker's helpers, the fault hooks, the NaN rule and the
  marker, each with its negative control), `tools/test_switch_registry.py`.

## Framebuffer fetch, linked samplers, arrays of textures and choices of handles (round 8)

Part A of round 8 (3.0.24, the desktop since its boot): no fault, no fallback; of the 440 `nir1` shader-cache entries
the boot's processes made, 209 were refusals, 161 of them framebuffer fetch (`the fragment argument kind
air.render_target`: Core Animation's and RenderBox's fragments read `[[color(n)]]`), 10 a constexpr sampler's global
defined twice differently. Round 8 took those two first, then the rest of round 7's list.

**Framebuffer fetch on the road** (ABI version 6, `NVMTL_AIR_NIR_COLOR_INPUTS`). How the SPIR-V road carries a
`[[color(n)]]` read: the translator's stage-input pass makes it an input attachment (`SubpassData`, not multisampled) at
set 3, binding 192 + n, `InputAttachmentIndex` n, read once at the entry with `OpImageRead` at offset (0, 0) as a vec4
of 32-bit floats (a float or half input) or unsigned 32-bit integers, then cut to the argument's components and
narrowed to a half (`passes/stage_input/mod.rs`, `resources/collapse.rs` `adapt_input_attachment_read`). The plugin
finds the bindings 192 + n in the module (`nvmtl_spirv_fetch_mask`) and, with fetch on (every process but
WindowServer), declares every pass's colour attachments as input attachments in `GENERAL` layout, puts set 3 (the
input-attachment layout) in the pipeline layout, binds the open pass's colour views there behind a by-region barrier
before each draw (`fetch_mask`), and draws a small triangle list one triangle at a time so later triangles read earlier
ones (`nvmtl_fetch_split`); with fetch off (WindowServer) set 3 holds the zeroed dummy image (`fetch_zero`); with fetch
emulated by copies (`NVMTL_FETCH_COPY=1`, WindowServer's `nvfetchcopy=1`) the module is rewritten to texel fetches of
copies (`nvmtl_fetch_copy.h`). Now: the frontend makes the same read, as NIR (`nvk/air/air_to_nir.c`, the
`air.render_target` branch of `air_bind_stage_input`): an image variable `glsl_image_type(SUBPASS, ...)` at set 3,
binding 192 + n, `data.index` n, and one `image_deref_input_attachment_load` at the entry with base n, range 1, offset
(0, 0), what `spirv_to_nir` and `vk_nir_lower_input_attachment_loads` make of that `OpImageRead`, so NVK lowers it as it
lowers the SPIR-V road's (`nir_lower_input_attachments` in `nvk_preprocess_nir`, which runs for NIR stages too); every
input declared is in `result.color_inputs`, read or not, as the module's decorations are; the reflection gives each as
the translator's `ColorInput` binding. The road's render pipeline (`nvmtl_vk_pipeline_create_nir`) takes the SPIR-V
road's `fetch_mask`/`fetch_zero` from that mask and its set 3, so the draw binds and splits exactly as before. A process
that emulates fetch by copies leaves such a pipeline to the SPIR-V road (the plugin does not ask for color inputs there);
so does an NVK older than version 6. An input of 16- or 8-bit integers stays refused (the translator does not convert
them), and one under a function constant: known false, zeros and nothing declared (`function_constant_disabled`), not
given, refused.

**A linked function keeps its own constexpr sampler.** The 10 refusals: RenderBox's `custom_effect_fragment` (and its
`accumulator_`, `filter_` and `primitive_custom_fragment` siblings) calls the effect through `custom_fn.MTL_VISIBLE_FN_REF`,
linked at pipeline creation; each module names its first constexpr sampler `@__air_sampler_state`, with different
states (the fragment's repeat and linear, `0x...80a92`; the effects' clamp-to-zero, pixel coordinates, `0x...88a00`, and
others), not equivalent. The translator's linker (`linked_functions.rs` `append_dependency_module`) appended the effect's
definition beside the fragment's, so its emitter resolved both functions' samplers to the last definition: on the SPIR-V
road the fragment sampled with the effect's state (`r_linksamp`, fixed); and it dropped the dependency's metadata, so a
linked function's own constexpr samplers were missing from `!air.sampler_states` (the emitter bound them, the
reflection, which the plugin binds from, did not list them). Fixed at the source: a dependency's local global that the
module defines with another line gets a fresh name (`name.linkedN`) with every use in that module; a line that differs
only in a trailing `, align N` is the same definition; the dependency's constexpr samplers are added to the module's
`!air.sampler_states` (new nodes after the module's highest one). A render pipeline's `_vfn`/`_ffn`, which the draw binds the
constexpr samplers and embedded resources of, are now the stages the pipeline was built from (the linked ones; the same
objects as the descriptor's when nothing is linked), not the caller's unlinked functions. The frontend drops, before LLVM parses the text, a declaration of a function the text defines and a
repeated declaration of the same signature (the linker leaves both; LLVM takes a name once); a function declared twice
with different signatures is refused.

**Arrays of textures** (`NVMTL_AIR_NIR_TEXTURE_ARRAYS`). `array<texture2d<T>, N>` at `[[texture(n)]]` arrives as a byval
pointer to N handles; element k is texture n + k. The translator under bindless-all (the default) reads every element
of a sampled array through the per-draw table and the bindless heap (`resources/texture_array.rs`
`route_texture_array_elements_through_heap`: the slot at table entry 64 + n + min(i, N - 1), low 32 bits masked to the
heap's 131072 slots, into the heap at set 2, binding 0, non-uniform), because the plugin declares every texture index
as its own count-1 binding and an `[N x image]` variable at 32 + n read element 1 past it; a written array is a
descriptor array at 480 + n. The frontend: an element whose index is known is texture n + k at its own binding (32 + n
+ k, 480 + n + k when written), as a `[[texture(n + k)]]` is; a sampled element chosen at run time takes the
translator's heap path exactly (`NVMTL_AIR_NIR_HEAP`, which the plugin sets when its layouts have the heap;
`result.resource_flags` `NVMTL_AIR_NIR_RES_HEAP`). A written element or a `texture_buffer` element chosen at run time,
and `array_ref<...>` (MPS's histograms pass it through objects in thread memory), stay refused. The reflection gives an
array's `array_length` and its descriptor count N, as the translator's.

**Texture calls through a choice of argument handles.** Apple's GL compiles a GLSL helper that takes a `sampler2D`
(Minecraft's `sample_lightmap`) by passing every texture and sampler and a switch on a literal the caller stored; after
the inliner and SROA the frontend met a phi of the argument handles. The translator folds such a phi to the one incoming
value its known branches leave (`passes/resource_phi_fold.rs`); the frontend now, when the function has a phi or select
of parameters in address spaces 1 and 2, runs LLVM's `sccp,instsimplify,simplifycfg,adce` after SROA, which folds the
same branches. A choice left after that stays refused where a texture call meets it.

**Argument indices from function constants** (`[[buffer(bidx + 1)]]`, `[[texture(tidx * 2)]]`: a
`__metal_implicit_attr_int_expr` global the static initializer fills) already translate with the constants' values, on
both roads (`fc_argindex`); the 572 of the cache sweep are refused only because the sweep gives no values.

**Argument buffers** (102 functions of the cache) are not done in round 8: a texture in an argument buffer is a
resource ID in memory (`NVMTLEmbedded.m`: bit 62 and a heap slot, bit 63 for a sampler), which the translator reads
through the heap, and the plugin also binds some of an argument buffer's resources into per-draw slots from the CPU
copy (embedded plans); matching both exactly is the next round's.

### Tested (round 8)

| test | what | tolerance |
|---|---|---|
| r_fetch | `[[color(0)]]` of an RGBA32Float attachment read and blended by hand, two instances (the second reads the first's) | 1e-6 |
| r_fetch_mrt | `[[color(0..2)]]` read as half4 (RGBA8Unorm, swizzled), float (R32Float), uint (R32Uint), two instances | rgba8 2 LSB, 1e-5, exact |
| r_fetch_noatt | `[[color(1)]]` read with no attachment 1: the dummy image's zeros | 1e-6 |
| r_linksamp | a fragment's constexpr sampler (nearest, clamp_to_zero) and a linked visible function's (nearest, repeat), both `@__air_sampler_state` in their modules | exact |
| r_handlechoice | textures and samplers chosen by a switch on a known value (built with `-O0`; skipped on the SPIR-V road, whose translator does not take that module) | 1/128 |
| tex_arrays | `array<texture2d<float>, 4>` read by known and run-time indices (one past the end: the last element), `array<texture2d<float, access::write>, 2>` written | 1e-6; rgba16f 2e-3 |
| fc_argindex | a buffer and a texture whose indices are function-constant expressions | 1e-6 |

- Through the plugin (`r8/final-runs.sh`, the translator of this tree, two runs on each road, one with the caches of
  the first, one with `PLUGIN_RUN_CORRUPT=1`; `xid_count` and `chan_gave_up` stayed at 0, and `chan_recovered` and
  `chan_dropped` rose only for the faults `fallback` injects on purpose, one channel rebuild in the harness's own
  process each; WindowServer logged no GPU error): on the road 88 pass (round 7's 81 and the seven above), `grid2d_base` skipped as before; the same eight as
  in round 7 take the SPIR-V road as they must. With `NVMTL_AIR_NIR=0` the same five as in rounds 4 to 7 fail (`fmath`,
  `fmath_precise`, `math_lib`, `tex_offset`, `align_misaligned`) and `tex_arrays` (element 1 of the written array is
  lost: the translator's descriptor array at 480 + n meets the plugin's count-1 bindings; old), `r_handlechoice` is
  skipped, the others pass. With `PLUGIN_RUN_CORRUPT=1` every test that dispatches or draws fails. The fetch tests with
  `NVMTL_NO_FBFETCH=1` (zeros) pass on both roads; with `NVMTL_FETCH_COPY=1` too they take the SPIR-V road and pass.
  `r_linksamp` with the installed 3.0.24 translator fails on the SPIR-V road (the fragment's sampler read as repeat).
  The frontend's reflection equals the translator's for every new function (`NVMTL_AIR_NIR_REFL_CHECK=1`).
- `sweep.py --reflect` over the AIR cache (round 5's list): of 10,814 functions the frontend translates 5,559 (round 6:
  5,517; 3,539 kernels, 689 vertex and 1,331 fragment functions), every reflection equal to the translator's (different
  0, not reflected 0); it refuses 5,253 (5,295); two are the MPS modules whose translator reflection does not finish.
  Refused, the first ten: a function constant read without its value 4,023, an argument index from one 572 (no values
  in the sweep), post-tessellation vertex functions 223, a stage input under a constant without its value 71,
  `array_ref` texture arrays 56, fragment argument buffers 44, vertex argument buffers 37, imageblocks 33, a
  `[[color(n)]]` input under a constant without its value 27, kernel argument buffers 21. Framebuffer fetch (56 in round
  6, apart from those 27) and the texture call through a choice of handles (42) are gone.
- WindowServer's functions on disk (SkyLight's and QuartzCore's metallibs, offline in a normal process): 173 of 211
  translate with reflections equal to the translator's (round 6: 166); refused: imageblocks 16, linear pixel-coordinate
  samples other than 2D `clamp_to_edge` 5, stage inputs and outputs under constants without values 7, the bounds rule
  of round 7 2, raster order groups 2, function constants without values 6. With each module's constants all 0 and all
  1 (26 variants): 10 equal, 8 not reflected (initializer-computed gates), 8 refused.
- Host: `tools/test_air_nir_plugin.py` (57, with the two round-8 checks and their negative controls),
  `tools/test_embedded_fast.py`, `test_fetch_copy.py`, `test_a8_framebuffer_fetch.py`, `test_graphics_bindings.py`,
  `test_address_snapshot.py`, `test_switch_registry.py`, `test_refusal_reasons.py`; the translator's unit tests (2,304,
  with the two linker tests) and its integration tests (2,333 pass; the four of `declared_capabilities_are_needed.rs`
  fail as they do at the round-7 commit: they inspect no fixture here).

## Argument buffers, bounds-checked buffers, pixel-coordinate samples and written arrays (round 9)

Part A of round 9 (3.0.25, the desktop since its boot, read only): one GPU fault, in Terminal at 19:32 (Xid 31, one
channel rebuilt; WindowServer logged nothing). Its pipeline on the road was QuartzCore's `buffer_image_blit_vert_lpf` /
`buffer_image_blit_frag_lpf` again, but not round 7's NaN: the fragment's helper invocations (the lanes of a 2x2 quad
outside the glyph's rectangle) read `bpr` bytes before the glyph buffer. On the SPIR-V road those lanes never read
anything: the plugin rewrites an invocation-independent fragment module that reads only physical buffers so that its
helper invocations return at the entry (`plugin/nvmtl_independent_helpers.h`, applied in `nvmtl_address_shader_g0`,
`plugin/nvmtl_vk.c`). Round 7's NaN fix was right, but Terminal had not run that pipeline on 3.0.24.

**Helper invocations return, as on the SPIR-V road.** The frontend decides the same thing on its NIR
(`air_helpers_independent`: no texture, image or sampler variable, no texture instruction, only plain loads, stores,
inputs and system values, and at least one global access, as `nvmtl_helpers_independent` asks of the module's
instructions and of a physical pointer type) and puts the whole entry under `if (!helper_invocation)`
(`air_guard_helpers`), saying so in `result.fragment_flags` (`NVMTL_AIR_NIR_FS_HELPERS_RETURN`, ABI version 7). The
tests `r_rleblit_helpers` and `r_qcblit_helpers` (QuartzCore's own functions) draw rectangles whose quads straddle the
buffer's start, with a 256 MB buffer behind the first: on 3.0.25 the road faults there (shown once, in the harness's own
process), now neither road does.

**The plugin's rewrites of a SPIR-V module, and the road** (what the SPIR-V road does to the translator's module before
or at pipeline creation, and where the road does the same or stays off). Line numbers are this commit's.

| rewrite (SPIR-V road) | where | the road |
|---|---|---|
| refuse a module that indexes the heap without one | `nvmtl_vk.c:6766` (compute), `:6510` (render) `nvmtl_heap_binding_refused` | asks for the heap only with its bindings (`NVMTL_AIR_NIR_HEAP`, `_ARGBUF` with five), `NVMTLAirNir.m:283` |
| buffer-address lowering, buffers kept as descriptors (`kept_roots`) | `nvmtl_vk.c:6768`, `nvmtl_address_shader_g` | the same buffers through their descriptors (`NVMTL_AIR_NIR_DESCRIPTORS`, below) |
| the table at 640 a Uniform block | `nvmtl_address_shader_g_uncached` | `NVMTL_AIR_NIR_TABLE_SSBO` off: the same uniform table |
| align guard, SAFE build on a misaligned binding | `nvmtl_vk.c:6996` `nvmtl_align_guard_pick` | `NVMTL_AIR_NIR_ALIGN4` build (`nvmtl_air_nir_safe_build`), the same switch |
| read-only metadata | `nvmtl_vk.c:5762` | access flags only, no effect on results |
| `InBounds` chains relaxed to plain ones | `nvmtl_vk.c:5686` `nvmtl_relax_physical_bounds` | plain 64-bit address arithmetic: the same addresses |
| helper invocations return | `nvmtl_vk.c:5689` `nvmtl_independent_helpers` | the same (`air_guard_helpers`, above) |
| the application profile's edits | `NVMTLAirNir.m:575` `nvmtl_app_profile_edit_module` | a function it edits stays on the SPIR-V road (`NVMTLAirNir.m:576`, `:768`) |
| the threadgroup-size seed | `nvmtl_vk.c:6752` `nvmtl_cvar_seed` | translated for the dispatch's size |
| the BDA probe's hashes | `NVMTLDevice.m:3043` | off the road with `NVMTL_BDA_PROBE_FILE` (`NVMTLAirNir.m:574`, `:754`, `:1087`) |
| A8 framebuffer-fetch remap, A8 variant | `nvmtl_vk.c:6525`, `NVMTLDevice.m:2574` | refused (`NVMTLAirNir.m:755`) |
| vertex amplification (multiview variants) | `NVMTLDevice.m:2586` | refused (`NVMTLAirNir.m:756`) |
| tessellation (TES patch, generated TCS and VS) | `nvmtl_vk.c:6544` `nvmtl_tess_patch_tese` | refused (`NVMTLAirNir.m:761`; the frontend refuses a post-tessellation vertex function); since round 10 the same patch made by the frontend, the same TCS and VS (below) |
| the GL uniform buffer | `NVMTLDevice.m:2658` | refused (`NVMTLAirNir.m:762`) |
| framebuffer fetch by copies | `nvmtl_vk.c:6620` | refused (`NVMTLAirNir.m:763`) |
| stencil export emulation | `nvmtl_vk.c:5243` `nvmtl_spirv_stencil_emu` | refused (`NVMTLAirNir.m:766`) |
| programmable sample positions | `nvmtl_vk.c:5584` | refused (`NVMTLAirNir.m:767`) |
| the fragment's set moved to 1 | `nvmtl_vk.c:6590` `nvmtl_spirv_retarget_set` | the frontend puts a fragment's resources in set 1 |
| varyings linked by user semantic | `NVMTLDevice.m:1313` `nvmtl_varying_link` | the same remap handed over as Locations (`NVMTL_AIR_NIR_VARYINGS`) |
| fetch mask and zeros | `nvmtl_vk.c:6593` | from `result.color_inputs` |
| vertex input component kinds | `nvmtl_vk.c:6562` `nvmtl_spv_input_kinds` | `result.vertex_input_kind` |
| `NVMTL_SKIP_FS` | `nvmtl_vk.c:6638` | a diagnostic of the SPIR-V road only |

NVK's own patches (`nak_nir.c`, `from_nir.rs`, `nvk_shader.c`) apply to both roads. Two differed: the helper return
(fixed) and the kept descriptors (fixed below).

**Argument buffers** (ABI version 7, `NVMTL_AIR_NIR_ARGBUF`, `NVMTL_AIR_NIR_TYPED_DUMMIES`). An `air.indirect_buffer`
argument is a buffer whose address comes from the table. What it holds is what Metal writes into it (tier 2): a texture
field its `gpuResourceID` (bit 62 and the texture's heap slot), a sampler field its own (bit 63, a sequence, the sampler
heap's slot), a pointer field a GPU address. The translator reads a handle loaded from memory through the bindless heap:
the low word masked to the heap's 131072 slots (2048 for samplers) picks the sampled image (set 2, binding 0), storage
image (2), uniform or storage texel buffer (3, 4) or sampler (1), non-uniform, slot 0 the typed dummy of the image's
shape (`passes/resources/dummy_slots.rs`). Fields it can bind per draw it does: a written texture that is one field of a
directly bound argument buffer at a known offset is the embedded binding 480 + its synthetic index (the highest
top-level texture index + 1, in field order), a sampler field 160 + its synthetic index when every sampler read from
memory is one (`meta/embedded.rs`). The frontend does exactly that (`air_ab_detect`, `air_handle_texture`,
`air_handle_sampler`), and loads through a pointer read from memory as the translator's `null_bda_load_helper` does (0
when the pointer is 0; stores unguarded). Its reflection lists the translator's `EmbeddedArgBufferTexture`,
`EmbeddedArgBufferSampler` and `EmbeddedArgBufferBuffer` bindings and argument-buffer fields; the per-draw slots it
reads go to the plugin as `air_nir_per_draw` in the reflection, and the plugin's embedded plan for a road pipeline binds
those and no others (`NVMTLEmbedded.m nvmtl_embedded_plan`). Two fixes on both roads: the plugin bound an argument
buffer's `texture_buffer` as an image (its texel buffer now, `nvmtl_bind_embedded`), and the translator lost element 1
of a written texture array in an argument buffer (`register_embedded_textures` now routes such an array, and a written
field loaded at a run-time offset, through the storage heap). An argument buffer that an index read from memory selects
within is one the translator keeps a descriptor (below): the frontend refuses it (`r_argbuf_data`).

**Buffers the translator keeps bounds-checked** (`NVMTL_AIR_NIR_DESCRIPTORS`). The translator's wrapper lowers a buffer
to its address unless an access chain indexes its runtime array with a value it counts as data and its pointers reach
only chains, loads, stores and `OpArrayLength` (`wrapper/src/buffer_addresses.rs kept_roots`); such a buffer stays a
storage-buffer descriptor, which a render pipeline bounds-checks (robustBufferAccess: a read past its end gives 0).
Round 7 refused a vertex or fragment function that indexed an unsized buffer with a loaded value; over the cache that
missed 30 functions the translator keeps a buffer of (Apple's GL `__main`: a sized byte buffer indexed through local
variables), which the road read unchecked. Now: the frontend finds, on the module as the request gives it (before LLVM's
inliner and SROA, as the translator reads it), every buffer a GEP indexes with something the translator may count as
data (a load, a call, a phi, an internal function's parameter, a kernel's grid position (push constants), a fragment's
`[[color(n)]]` input, 24 values deep) and refuses with those in `result.descriptor_wanted`. The plugin then makes the
translator's module (`nvmtl_function_spirv`), lowers it as the SPIR-V road's pipeline does and reads the set-0 storage
buffers left below binding 32 (`nvmtl_vk_descriptor_buffers`, `nvmtl_air_nir_kept_buffers`), and asks again with them.
The frontend reads those buffers through their descriptors (the stage's set, binding n, the pipeline's robustness,
32-bit offsets), in components of 8, 16 and 32 bits: NVK checks a bounds-checked access component by component against
the range rounded up to 4 bytes (`nir_lower_explicit_io`, `NVK_SSBO_BOUNDS_CHECK_ALIGNMENT`), so such a component reads
what the translator's module reads whether that reads it alone or within its aligned word. Refused with a message: a
64-bit component (the translator reads one as one value in some modules and as two words in others, which differ when
the buffer ends between them), a store (guarded against offsets past 4 GiB in one of its forms and not the other), an
access below its natural alignment, and the pointer used as a value; a phi or select of one buffer's pointers stays its
offset (RenderBox's uber vertex function searches its segments that way). The plugin binds them as the SPIR-V road does
(`nvmtl_air_nir_masks`: bits 0-31). A kernel without buffer robustness (the default) is not asked: below 4 GiB its kept
buffer is at the same address either way. Over the 2,541 vertex and fragment functions of the cache, no buffer the
translator keeps is left unasked (`airsweep` with `AIRSWEEP_KEPT_ALL=1`); 215 are asked (for 56 the translator keeps one
of the buffers asked about), 187 then translate, 28 are refused. A buffer bound at an offset below NVK's 16-byte
storage-buffer alignment cannot be a descriptor: the plugin binds the dummy there on both roads (old on the SPIR-V road;
the SAFE build of a kernel without robustness now reads every buffer through its address, below).

**Pixel-coordinate samples, as the translator lowers them.** A sampler with pixel coordinates whose state is known here
(constexpr, or given by the request): the hardware filter at `coord / size` only for a 2D linear `clamp_to_edge` sample
with no mip filter, level 0 (none outside a fragment function: a fragment's implicit sample would let the hardware pick
a level) and no offset (`sample.rs pixel_linear_hw_coord`); every other linear sample of a float texture (1D, 2D, 3D, 2D
arrays, any level, offsets, every address mode the words carry: Metal's compiler allows `clamp_to_zero`, `clamp_to_edge`
and `clamp_to_border`, the translator also emulates `repeat` and `mirrored_repeat`) the two, four or eight texels at
`floor(coord - 0.5)` weighted by the fraction, the coordinate first kept finite (NaN to -9) and, for the periodic modes,
wrapped into one period (`lower_pixel_linear_sample`, `clamp_pixel_coord_component_finite`); a nearest sample, an
integer texture's or an array's the texel at `floor(coord)` addressed by the modes (`build_pixel_fetch_coord`); a gather
the four texels around `coord - 0.5` (`lower_pixel_gather_2d`). Before, the frontend sent a fragment's implicit-level
sample, a depth texture's, a gather and a sample with an offset through the hardware filter. Refused, as the translator
refuses them (`StaticSamplerState::validate_lowering`): mixed min and mag filters, linear mips, anisotropy, an LOD bias
or minimum clamp, a min/max reduction, a border other than transparent black; and bicubic samples (the translator's
sixteen-texel emulation is not ported).

**Written texture arrays, on both roads.** The translator declared `array<texture2d<T, access::write>, N>` (and arrays
of `texture_buffer`s) as one array binding at 480 + n, which the plugin's layout holds with one descriptor: every
element but the first was lost (`tex_arrays` failed on the SPIR-V road since round 8).
`resources::split_storage_texture_arrays` now gives an element chosen by a constant index its own binding (480 + n + k;
32 + n + k for a sampled `texture_buffer`), as the frontend does, and reads a written image's element chosen at run time
through the storage heap at the slot the per-draw table holds for texture n + min(index, N - 1). The frontend reads such
an element the same way (it refused it), and every heap image access is non-uniform, as the translator decorates it. The
plugin writes a bound storage texture's view at binding 2 of its table slot (`nvmtl_bl_storage`; the slot's sampled view
came from `nvmtl_bl_slot`), reset when the slot is dropped. A `texture_buffer` element chosen at run time keeps the
translator's array binding and is refused.

**MPS's `array_ref` of textures.** Its length is a function constant's; the translator reaches the texture indices left
from its base, 128 at most, every element through the heap; an array argument reaching past index 128 keeps the elements
below it, as the translator clamps them. MPS's four batch copy kernels now translate with their constants, reflection
equal to the translator's (`tex_aref` rewrites an `array<>` argument to an `array_ref` to test it on the card). The 55
others link MPS's visible functions through the `array_ref` (`prefixPrimary_*.MTL_VISIBLE_FN_REF`) and call
`air.get_null_texture_2d`: refused; they need visible-function linking for kernels on the road and null texture handles.

**Post-tessellation vertex functions** (223 of the cache) stay refused. The plugin's tessellation path works on the
translator's TessellationEvaluation module: it reads it (`nvt_scan_tese`), patches its spacing, vertex order and
patch-id input (`nvmtl_tess_patch_tese`) and builds a TCS and a pass-through VS from what it read
(`nvmtl_tess_make_tcs`, `nvmtl_tess_make_vs`). To feed it from the road the frontend would make a
`MESA_SHADER_TESS_EVAL` shader with the translator's patch-input Locations, `gl_TessCoord` and patch id, the plugin
would set those modes on NIR and generate the TCS and VS from a description in the result instead of the module, and NVK
would take a pipeline mixing SPIR-V and NIR stages; none of that exists.

**Refusals confirmed.** A kernel with an imageblock argument (33) is refused (`ib_refuse`): the frontend has no tile
memory. A stage input or a varying under a function constant the pipeline does not give: the translator reads it as 0
(the argument does not exist), the frontend cannot know the pipeline means 0 and refuses (`r_fcin_missing` checks that
the pipeline takes the SPIR-V road and draws right there).

**The SPIR-V road's five old failures**, decided by the Metal Shading Language specification and fixed in the
translator, so both roads pass the same tests:
- `fmath`, `fmath_precise` (fma): the specification's accuracy tables (section 8.2 in version 4.1) give single-precision
  `fma` as correctly rounded, one rounding. GLSL.std.450's `Fma` reaches NIR as `ffma_weak`, which NIR splits into a
  multiply and an add when it may contract; the translator now decorates it `NoContraction`, which keeps it fused, as
  the frontend's `ffma`.
- `math_lib` (asin + acos): GLSL.std.450's `Asin` and `Acos` are polynomial approximations ~1e-4 off near +-1, far
  outside the few ulp the specification's tables give them; the translator now computes `atan2(x, sqrt(max(1 - x*x,
  0)))` and `atan2(sqrt(max(1 - x*x, 0)), x)` (`lower_metal_asin_acos`), as the frontend does (whose `fmax` now keeps
  infinities as vtn's GLSL `FMax` does).
- `tex_offset`: a sample's offset is an `int2` (signed); one known only at run time that arrived as uint words was
  converted unsigned (-4 became 4294967292) in `dynamic_i32_offset_components`; now signed.
- `align_misaligned`: Metal asks a device buffer's binding offset to be aligned to the type the function reads
  (`setBuffer:offset:atIndex:`); the plugin's align guard runs a SAFE build when it is not, as Apple's GPUs read it. The
  guard did not see a buffer the lowering kept a descriptor, and a descriptor cannot hold offset 4. The guard now counts
  those accesses (`wrapper/src/align_guard.rs`), and the SAFE build of a kernel without buffer robustness lowers every
  buffer to its address (`nvmtl_lower_buffer_addresses_ex` flag 8). With `NVMTL_COMPUTE_ROBUST=1` the test is skipped: a
  bounds-checked descriptor still cannot be bound there.

**A sampler's heap slot outlived its sampler, on both roads** (found by a final run: `r_argbuf_data` one pixel one 8-bit
step off, once in about forty runs). A heap slot names one sampler state for the process
(`nvmtl_vk_bindless_sampler_slot`, keyed by the VkSampler), but the sampler interner destroyed the VkSampler when the
last sampler object of that state was released. A sampler of another state made later at the same handle was given the
old slot, whose descriptor still named the destroyed sampler: r_argbuf's argument-buffer samplers read as nearest
`repeat` (the pixel was `clamp_to_edge`'s texel 15 read as texel 0, and the misses at pixel (0,0) were the fragment
`Inner`'s `mirrored_repeat` read as `repeat`), 57 of 600 setups when its resources were made again in one process
(`PLUGIN_RUN_TIMES`). The heap now holds a reference on each sampler it places (`nvmtl_sampler_retain`); 600 of 600
pass. `r_argbuf_reuse` makes six samplers of other states, each released before the next, then r_argbuf's five, and
fails when two share a slot with different states: 6 of 6 runs without the fix, none with it.

### Tested (round 9)

| test | what | tolerance |
|---|---|---|
| ab_kernel | a kernel's argument buffer written by the CPU (tier 2): a texture and sampler, a device buffer, an inline constant, arrays of textures (known and run-time indices) and samplers, a nested one, a written texture, an array of argument buffers indexed at run time | 1/128 linear, 1e-6, 2e-3 rgba16f |
| ab_encoder | argument buffers through `MTLArgumentEncoder`: lengths, a nested encoder, an array of them, written texture arrays, texture buffers read and written | exact |
| r_argbuf | argument buffers in a vertex and a fragment function: fields, arrays of textures and samplers indexed at run time (instance, position), nested ones, arrays of them | 4e-5 |
| r_argbuf_data | r_argbuf indexed by values read from buffers: the translator keeps the argument buffer a descriptor; SPIR-V road only | 4e-5 |
| r_rleblit_helpers, r_qcblit_helpers | quads straddling a buffer's start with 256 MB behind: helper invocations return | 1 LSB |
| r_oob, r_oob_nospace | a palette read at indices the data gives, past its end (0) and past 4 GiB (the 32-bit offset wraps), with and without `air.address_space` | exact |
| r_oob2 | a vertex function's palette past its end, 8- and 16-bit elements at buffers' tails (13 and 10 bytes), offsets past 4 GiB | exact |
| r_bsearch | a binary search through a phi and a select of pointers into a bounds-checked buffer, the bound past its end reading 0 | exact |
| r_buffers, r_nospace | round 4's, now through the descriptors the translator keeps | exact |
| oob_kernel | `NVMTL_COMPUTE_ROBUST=1` only: a kernel's bounds-checked palette past its end and past 4 GiB | exact |
| tex_pixmodes | pixel-coordinate samples, linear and nearest, edge and zero, 1D, 2D, 3D, 2D arrays, level 1, offsets, gathers, NaN coordinates | 2e-6; the hardware filter 0.035 |
| tex_pixwrap | the same with repeat and mirrored_repeat (state words rewritten in the module) | 2e-6 |
| tex_pixborder | a pixel-coordinate sampler with an opaque border: refused | - |
| r_pixfrag | a fragment's implicit-level pixel-coordinate samples (the emulation), level(0) (the hardware filter), an offset | 2e-6; 0.035 |
| tex_warrays | a written texture array indexed at run time and past its end, texture_buffer arrays by known indices | exact |
| tex_aref | an `array_ref` of textures, known and run-time indices, one past the bound ones | 1e-6 |
| r_fcin_missing | a stage input under a constant not given: SPIR-V road only | 1e-4 |
| ib_refuse | an imageblock argument: refused | - |
| r_argbuf_reuse | r_argbuf after six samplers of other states held heap slots and were released: no slot changes its state | 4e-5 |

- On the card (`tools/air-nir/plugin-run.sh` with the development plugin, this tree's NVK and the rebuilt translator,
  `MESA_SHADER_CACHE_DISABLE=true`; the four fault counters the same before and after every run: Xid 0, recovered 3,
  gave up 0, dropped 3, none new; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 106 pass twice and once with
  the first run's caches (97 on the road; `fc_refuse`, `fc_kernel_c`, `fc_kernel_none`, `fc_texture_none`, `r_primid`,
  `r_fcin_missing` and `r_argbuf_data` take the SPIR-V road as they must; `ib_refuse` and `tex_pixborder` are refused by
  both), `grid2d_base` and `oob_kernel` (only with `NVMTL_COMPUTE_ROBUST=1`) skipped. With `NVMTL_AIR_NIR=0` 105 pass
  twice, `r_handlechoice` skipped as well: none fails on the SPIR-V road (five did in rounds 4 to 8). With
  `PLUGIN_RUN_CORRUPT=1` every test that dispatches or draws fails on both roads (the six that pass are refusals).
  Compute with `NVMTL_COMPUTE_ROBUST=1`: 66 pass on each road (`oob_kernel` among them), `align_misaligned` skipped. The
  fetch tests with `NVMTL_NO_FBFETCH=1` pass on both roads and with `NVMTL_FETCH_COPY=1`; the seven pixel-coordinate
  tests with `NVMTL_NO_PIXEL_HW_FILTER=1` pass on both roads; `r_argbuf`, `r_argbuf_data` and `r_argbuf_reuse` each made
  50 times from their setup in one process (`PLUGIN_RUN_TIMES=50`) pass 150 of 150 on each road; the `ws_marker` trio
  passes.
- `sweep.py --reflect` over the AIR cache (round 5's list): of 10,814 functions the frontend translates 5,636 (round 8:
  5,559; 3,565 kernels, 718 vertex and 1,353 fragment functions), every reflection equal to the translator's (different
  0, not reflected 0); it refuses 5,176 (5,253); two are the MPS modules whose translator reflection does not finish.
  215 asked again with descriptor buffers: 187 then translate, 28 are refused. Refused, the first ten: a function
  constant read without its value 4,026, an argument index from one 572, post-tessellation vertex functions 223, a stage
  input under a constant without its value 72, a texture argument under one 59, imageblocks 33, a sample with a minimum
  LOD clamp 30, a `[[color(n)]]` input under a constant without its value 27, an output under one 24, a kernel's
  `stage_in` 17. Argument buffers (102 in round 8) and `array_ref` texture arrays (56) are gone from the list.
- WindowServer's functions on disk (offline in a normal process): 177 of 211 translate with reflections equal to the
  translator's (round 8: 173; 10 of them after the descriptor retry); refused: imageblocks 16, function constants
  without values 9, stage inputs under constants without values 5, outputs under one 2, raster order groups 2. With each
  module's constants all 0 and all 1 (26 variants): 12 equal, 14 not reflected (initializer-computed gates).
- Host: `tools/test_air_nir_plugin.py` (with the descriptor-mask and kept-buffer checks), `test_embedded_fast.py`,
  `test_a8_framebuffer_fetch.py`, `test_graphics_bindings.py`, `test_address_snapshot.py`, `test_switch_registry.py`,
  `test_refusal_reasons.py`, `test_cgl_gld_guard.py`, `test_host_buffer_release.py`, `test_import_cache_limit.py`,
  `test_mem_unmap_no_double_free.py`, `test_nocopy_once.py`, `test_nvk_local_map.py`, `test_readonly_copyback.py`,
  `test_static_sampler_device.py`, `test_texrc.py`, `test_submission_copies.py`, `test_slot_handle_guard.py`,
  `test_surfin_zero_plugin.py`, `test_zink_subdata_stage.py`, `test_opengl_perf.py` pass; `test_fetch_copy.py` skips (no
  glslangValidator).
- The translator's tests with `--no-fail-fast` (round 8's run stopped at the first failing test binary): 2,534 pass and
  24 fail, the wrapper's 61 pass and 2 fail, and round 8's translator tree fails exactly the same 26
  (`r9/ttests-r8.sh`). Of them 17 need more fixtures than the 5 public ones shipped (`deterministic_output`,
  `declared_capabilities_are_needed`, `live_module_scope_variables`, `name_independence`,
  `nonwritable_covers_the_module`, `reflection_*`, `no_module_needs_a_geometry_stage`: "swept almost nothing"); five
  report the bindless heap's set 2, binding 0 as declared and not reflected (the plugin binds the heap itself); two
  check image shapes (a texel-read cube reflected as a cube, not the 2D array it binds; one of four textures given a
  shape); the wrapper's two read a module from a literal `$HOME` path.

## Tessellation, raster order groups, dual-source blending, minimum-LOD clamps and kept buffers (round 10)

Part A of round 10 (3.0.26, the desktop since its boot, read only): clean. Terminal on the road (4 pipelines, none on
SPIR-V, no fault, no fallback list), no Xid, channel recovery, device loss or "AIR to NIR off in" anywhere, the four
counters 0, WindowServer 62 of 64 pipelines on the road and no GPU error, no crash or hang report. Of 204 nir1 entries
since the boot 57 were refusals: 55 the descriptor retry's first request, a dual-source colour output (taken now) and a
kernel reading a function constant its request does not give.

**Post-tessellation vertex functions take the road** (ABI version 8, `NVMTL_AIR_NIR_TESS`). The plugin's tessellation
path works on the translator's TessellationEvaluation module: it sets the module's spacing and vertex order, moves its
`PrimitiveId` to a per-patch input at the Location after every other (`nvmtl_tess_patch_tese`), and builds a
tessellation control stage that writes every input the module declares, pulled from the vertex buffers by the vertex
descriptor, with the patch id and the factors (`nvmtl_tess_make_tcs`), and a pass-through vertex stage. The frontend
now makes that same evaluation stage (`MESA_SHADER_TESS_EVAL`): each control-point field an input array of n at its
Location (the accessor `X.MTL_CONTROL_POINT_FN(index, ...)` reads it, as `lower_patch_control_point_calls`), each
`patch_input` and a TES's `[[instance_id]]` a per-patch input at theirs (instance_id after the highest the metadata
names, `tessellation_system_input_location`), `[[position_in_patch]]` the tessellation coordinate, `[[patch_id]]` the
per-patch input after every other, the spacing and vertex order the request gives (`tess_spacing`, `tess_order`: the
plugin's own mapping of Metal's partition mode and winding, `NVMTL_TESS_ORDER_FLIP` included), the reflection's
`TessellationInterface` and stage `TessellationEvaluation` equal to the translator's. The result lists the inputs
(`tess_inputs`, `tess_patch_id_location`), the plugin builds its control and vertex stages from them as from the module
(`nvmtl_air_nir_tese`), and the pipeline holds the two SPIR-V modules beside the NIR evaluation and fragment stages: Mesa's
`vk_pipeline` takes a NIR or a SPIR-V stage each on its own, and merges the tessellation modes of the stages. The
pipeline's tessellation description (factor format, control points, amplification, the instance Location) is made once
for both roads (`nvmtl_tess_desc_make`), from the reflection on the road; `patchType` and `patchControlPointCount` read the
reflection of a function made without the translator. Refused, as the SPIR-V road refuses the pipeline: an input other
than a 32-bit scalar or vector (the control stage writes no other), an isoline patch. All 223 post-tessellation
functions of the AIR cache (SceneKit's) now translate with reflections equal to the translator's.

**Raster order groups, as the translator binds them.** The translator reads `air.raster_order_group` only of a fragment
imageblock's members (pixel interlock there); a `[[color(n)]]` input, a texture or a buffer in a group it binds as one
without it, with no interlock (WindowServer's `inplace_copy_lpf`/`_lph`, QuartzCore's, carry one on a written texture).
The frontend now does the same; a group on anything else stays refused. Like the SPIR-V road, the road does not order
those accesses as Metal does.

**Imageblocks stay refused, by kind.** An implicit imageblock is a tile function's view of the colour attachments, which
the plugin runs only through the translator's rewrite of its AIR (`NVMTL_TILE_SHADING`, `tile_imageblock.rs`), a module
that stays on the SPIR-V road; an explicit one (`imageblock_data`, `write_imageblock_slice_to_texture_2d`: MPS's Lanczos
and DoG kernels, CoreAnimation's variable blur) the translator stages in a workgroup array whose width, capacity and cell
scale its IR analysis infers (`native/ir`: the cross-coordinate cells, the APV extent, `threads_per_threadgroup`, the lane
scales) and copies through its slice writer, which are not ported.

**Dual-source blending** (`[[color(0), index(1)]]`): the frontend's Location 0 output of index 1 (`data.index`, which
`nir_lower_io` hands NAK as the dual-source blend index), as the translator decorates it `Index 1`; the result says so
(`NVMTL_AIR_NIR_FS_DUAL_SOURCE`). The pipeline checked a dual-source blend against the fragment's SPIR-V, which made the
translator run for a fragment made without it; the road asks the result, and the SPIR-V road checks the module it makes.

**Minimum-LOD clamps, fixed on both roads.** Metal's `min_lod_clamp(c)` keeps a sample at level c or above; the
translator applied it only to gradient samples, so a sample with `bias(b)` and `min_lod_clamp(c)` read levels below c
(D3DMetal's converted shaders pass one with every sample: the 30 `shader_main_*` fragments the cache refused for it).
With the device's `shaderResourceMinLod` (now enabled at device creation; the translator's capability bit 4 and its SPIR-V
cache tag `-ml1`), an implicit level takes the clamp as `MinLod` and an explicit one is raised to it (GLSL `FMax`), colour
and depth samples alike (`apply_sample_min_lod_clamp`; the owned-module contract takes `ImplicitLod` with `MinLod`). The
frontend applies it the same way (`NVMTL_AIR_NIR_MIN_LOD`, `nir_tex_src_min_lod`; a gradient sample's always, as the
translator's); a clamp on a nearest fetch, a gather, a comparison, a pixel-coordinate or a bicubic sample stays refused
(the translator's lowering of those has no place for it). Without the device's clamp a clamp on a sample without
gradients is not applied, on both roads, as before. Found on the way: an integer texture sampled through an argument
sampler in a fragment function was sampled at its implicit level on the road, where the translator samples level 0
(`force_lod0`); now level 0, its bias dropped.

**Bicubic samples, as the translator emulates them** (`lower_pixel_bicubic_sample`): the sixteen texels (four in 1D)
around `coord - 0.5`, each weighted by Catmull-Rom's weights of the fraction (the same operations in the same order),
addressed by the sampler's modes, zero outside where it clamps to zero, at the level given; pixel coordinates and
normalized ones (scaled by the size at that level), 1D and 2D float textures.

**Buffers the translator keeps bounds-checked: stores, 64-bit values, argument buffers.** Which of the translator's
access forms a module has is now read off the module by the plugin (`nvmtl_air_nir_kept_forms`, request
`descriptor_elem_bits` and `descriptor_store_guarded`): the scalar width of each kept buffer's runtime-array element, and
whether a store to it sits under a 64-bit compare (the raw store, `emit_raw_store`: a byte offset at most
`UINT32_MAX - (size - 1)`). The frontend reads a 64-bit value from an array of 64-bit elements as one value (NVK checks
it whole: 0 when it straddles the end) and from a word array as two words, low first, each checked; it stores components
of the element's width (64 bits to a word array as two words), at the 32-bit offset the typed access computes, when the
module does not guard them; anything else to a kept buffer stays refused. An argument buffer the translator keeps a
descriptor (an index read from memory selects within it) is read the same way: its handles' low words, its pointers' two
words, its fields where they are (`r_argbuf_data`, on the SPIR-V road only until now). A kept buffer bound at an offset
below NVK's 16-byte storage-buffer alignment cannot be a descriptor: both roads bind the plugin's dummy there and read
it as it is (`r_oob_misaligned`); Metal would read the buffer from that offset, and a store through such a binding writes the
shared dummy, on both roads. **Still refused**: an array of `texture_buffer`s indexed at run time. The translator keeps
it one array binding, which the plugin's layout holds with one descriptor, and the SPIR-V road reads its elements wrongly
(`tex_tbarray`: zeros); none of the cache's functions does it.

**MPS's null textures stay refused.** The 55 kernels (`MPSTextureFunctions`, `MPSHistogram`) link visible functions MPS
supplies at pipeline creation (`prefixPrimary_*`, `postfixPrimary_*`: none of them in the AIR cache, so their linked form
cannot be checked offline) and call `air.get_null_texture_*`, which the translator lowers to a placeholder image it
declares at the first texture binding its own module leaves free, tracking the value (`lower_get_null_texture`,
`default_null_image_of`, `null_image_values`); the frontend reproduces neither and refuses, naming it. A linked kernel's
text reaches the frontend as any other.

### Tested (round 10)

| test | what | tolerance |
|---|---|---|
| r_tess_quad | quad patches, integer spacing, factor 4: s^2, t^3 and (s - 1/2)^2 piecewise linear at i/4, a tint per patch, the patch id | 2e-5 |
| r_tess_pow2 | pow2 spacing at factor 3: 4 segments | 2e-5 |
| r_tess_fodd, r_tess_feven | fractional odd (2.5) and even (3.5) spacing: symmetric segments, not the uniform subdivision | 2e-5 |
| r_tess_ccw | counter-clockwise output: the other face | 2e-5 |
| r_tess_tri | triangle patches, factors from a kernel per patch (one 0: not drawn), two instances, a buffer at the instance | 1e-4 |
| r_rog | raster order groups on `[[color(0)]]`, a written texture and a device buffer, two instances | 1e-6 |
| r_dual | `[[color(0), index(1)]]` blending attachment 0 with Source1Color and Source1Alpha | 1e-6 |
| r_minlod | min_lod_clamp with bias (constant and from a buffer), with gradients, and of 0, on a 7-level texture | 1e-6 |
| tex_bicubic | bicubic samples, normalized and pixel, 1D and 2D, every address mode, a level, offsets | 5e-5 |
| r_kept | a kept ulong palette past and straddling its end, a float and a ulong buffer written past their ends | exact |
| r_oob_misaligned | a kept palette bound at offset 4: the dummy as it is, the same on both roads | exact |
| r_argbuf_data | (round 9's) an argument buffer the translator keeps a descriptor, now on both roads | 4e-5 |
| tex_tbarray | `texture_buffer` arrays indexed at run time: refused | - |

A test marked `road` (render) or `MUST_ROAD` (compute) must take the road when it is on; with round 9's NVK and plugin
each of these takes the SPIR-V road and fails there (`r10/oldbuild.sh`), and with 3.0.26's translator `r_minlod` reads
level 0 on the SPIR-V road. The tessellation tests' attachments are equal byte for byte on both roads, and with
`NVMTL_TESS_ORDER_FLIP=1` (the negative control) `r_tess_quad` and `r_tess_ccw` fail on both.

- `sweep.py --reflect` over the AIR cache (round 5's list, `r10/sweeps.sh`): of 10,814 functions the frontend translates
  5,893 (round 9: 5,636; 3,565 kernels, 941 vertex and 1,387 fragment functions), every reflection equal to the
  translator's (different 0, not reflected 0); new: the 223 post-tessellation functions, 30 fragments with a
  minimum-LOD clamp, 4 with a raster order group; none that translated before is refused now. It refuses 4,919 (5,176);
  the two MPS modules whose translator reflection does not finish stay crashes. 437 asked again with descriptor
  buffers: 409 then translate, 28 are refused. Refused, the first ten: a function constant read without its value
  4,026, an argument index from one 572, a stage input under a constant without its value 72, a texture argument under
  one 59, a `[[color(n)]]` input under one 27, implicit imageblocks 26, an output under a constant 24, a kernel's
  `stage_in` 17, `amplification_id` 14, an instance acceleration structure 13 (explicit imageblocks 7).
- WindowServer's functions on disk (offline in a normal process): 179 of 211 translate with reflections equal to the
  translator's (round 9: 177: QuartzCore's `inplace_copy_lpf`/`_lph`); refused: implicit imageblocks 13, function
  constants without values 9, stage inputs under constants without values 5, explicit imageblocks 3, outputs under one 2.
  With each module's constants all 0 and all 1 (26 variants): 12 equal, 14 not reflected (initializer-computed gates).
- On the card (`tools/air-nir/plugin-run.sh` with the development plugin, this tree's NVK and the rebuilt translator,
  `MESA_SHADER_CACHE_DISABLE=true`, `r10/final-runs.sh`; the four fault counters 0 before and after every run, none
  new; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 119 pass twice and once with the first run's caches
  (110 on the road; `fc_refuse`, `fc_kernel_c`, `fc_kernel_none`, `fc_texture_none`, `tex_tbarray`, `r_primid` and
  `r_fcin_missing` take the SPIR-V road as they must; `ib_refuse` and `tex_pixborder` are refused by both),
  `grid2d_base` and `oob_kernel` skipped. With `NVMTL_AIR_NIR=0` 118 pass twice, `r_handlechoice` skipped as well. With
  `PLUGIN_RUN_CORRUPT=1` every test that dispatches or draws fails on both roads (the seven that pass are refusals).
  Compute with `NVMTL_COMPUTE_ROBUST=1`: 68 pass on each road. The fetch tests and `r_rog` with `NVMTL_NO_FBFETCH=1`
  pass on both roads and with `NVMTL_FETCH_COPY=1`; the pixel-coordinate tests and `tex_bicubic` with
  `NVMTL_NO_PIXEL_HW_FILTER=1` pass on both roads; the three argument-buffer tests 50 times from their setup pass 150 of
  150 on each road; the new render tests' attachments are equal byte for byte on both roads (16 of 16); the `ws_marker`
  trio passes. Found by a whole run: the plugin's 256-byte dummy buffer, bound for a kept buffer at a misaligned offset
  and behind a texel-buffer dummy, holds what an earlier draw wrote through a dummy binding (0xff where `r_oob_misaligned`
  read), on both roads; the test now reads it as it is.
- The translator's tests (`r10/ttests.sh`, `--no-fail-fast`): 2,595 pass and 26 fail, exactly the 26 that 57b79dda's tree
  fails (round 9's list: fixtures the public tree does not ship, the heap's set 2, two image shapes, the wrapper's
  literal `$HOME` path); the three new ones (`min_lod_clamp_tests`) pass.
- Host: `tools/test_air_nir_plugin.py` (a new check of the tessellation road and its negative control),
  `test_embedded_fast.py`, `test_a8_framebuffer_fetch.py`, `test_graphics_bindings.py`, `test_address_snapshot.py`,
  `test_switch_registry.py` (docs/SWITCHES.md regenerated: NVMTLAirNir.m reads `NVMTL_TESS_ORDER_FLIP`),
  `test_refusal_reasons.py`, `test_cgl_gld_guard.py`, `test_host_buffer_release.py`, `test_import_cache_limit.py`,
  `test_mem_unmap_no_double_free.py`, `test_nocopy_once.py`, `test_nvk_local_map.py`, `test_readonly_copyback.py`,
  `test_static_sampler_device.py`, `test_texrc.py`, `test_submission_copies.py`, `test_slot_handle_guard.py`,
  `test_surfin_zero_plugin.py`, `test_zink_subdata_stage.py`, `test_opengl_perf.py` pass; `test_fetch_copy.py` skips (no
  glslangValidator).
- Left: imageblocks (the translator's tile rewrite and cell staging), null textures, run-time `texture_buffer` arrays
  (and the SPIR-V road's wrong reads of them), a store to a kept buffer in the translator's raw form (its 4 GiB guard) and
  64-bit values in kept buffers of mixed element widths; Metal's ordering of raster order groups and its reads of a kept
  buffer bound at a misaligned offset, on both roads.

## Kept buffers where Metal binds them, unbound bindings, texture_buffer arrays and the raw form (round 11)

Packages: 3.0.28 holds the round up to 285dc748 (never installed); 3.0.29 holds all of it, the work marked "after
3.0.28" below included.

Part A of round 11 (3.0.27, the desktop since its boot, read only): clean. The installed files are the signed 941c6185
package's; WindowServer on the road (62 of 64 render pipelines, its compute ones too), the crash marker cleared after 60
s; no Xid, channel recovery, device loss or "AIR to NIR off in", no fallback list, the four counters 0, no crash or
hang report. Of 189 nir1 entries since the boot 52 are refusals, all the descriptor retry's first request.

**A kept buffer bound at a 4-byte offset is read where Metal binds it, on both roads.** A buffer the translator keeps
a bounds-checked storage-buffer descriptor (indexed with a value read from memory) could not be a descriptor at an
offset below NVK's 16-byte `minStorageBufferOffsetAlignment`, and both roads bound the plugin's 256-byte dummy there
(`r_oob_misaligned` read the dummy). NVK now gives the plugin's instance (engine `NVMTL`) 4-byte storage-buffer offsets
(`nvk-air-nir.patch`: the drirc option `nvk_ssbo_align_4b`, which upstream sets for vkd3d), and the plugin binds such a
buffer at its offset when it is a multiple of the device's alignment, and of 8 as well for a buffer whose module reads
64-bit or mixed-width elements there (`kept8`, from the lowered module on the SPIR-V road and from the descriptor retry
on the road: a 64-bit access promises 8 bytes). The base address is then only 4-byte aligned, so what an access through
it promises is the align guard's, as a device buffer's: render modules are already built without promises above their
scalars (the SPIR-V road's SAFE build, which clamps kept accesses too; the frontend's accesses to such a buffer now take
`NVMTL_AIR_NIR_ALIGN4` as at most their components' size: a 64-bit value split in two would read its low half where the
module's whole read gives 0), and a kernel's are guarded at dispatch (the road's compute guard now covers its
descriptor buffers). An offset that is not a multiple of 4 (or of 8 for `kept8`) still cannot be matched: Metal itself
requires the data type's alignment there.

**Unbound bindings are not shared any more.** Every storage buffer, texel buffer and address-table entry with nothing
bound read and wrote the same 256-byte dummy, so a draw that wrote through one changed what later draws read through
another (round 10 found 0xff in it). Now a storage buffer of a bounds-checked pipeline with nothing usable bound is a
null descriptor (`VK_EXT_robustness2`'s `nullDescriptor` only: it reads 0 and drops stores), the address table's unbound
entries, written texel buffers and an unchecked kernel's storage buffers are a write dummy of their own (heap binding 4
too), and the zero dummy is only ever read (sampled texel buffers, the GL uniform buffer).

**Raster order groups stay unordered.** Metal orders the accesses of a raster order group between overlapping
fragments; Vulkan's way is `fragmentShaderPixelInterlock` (`VK_EXT_fragment_shader_interlock`), which NVK does not
expose on any GPU in this tree (its extension table has no entry, and NAK has no lowering of
`begin/end_invocation_interlock`: only the SPH's interlock-ticket field). Both roads keep binding these groups as the
translator does, without interlock; nothing changed.

**Arrays of `texture_buffer`s indexed at run time, on both roads.** The translator kept such an array one array binding
(32 + n with N elements, 480 + n when written), which the plugin's layout holds with one descriptor: every element but
the first read zeros on the SPIR-V road, and the frontend refused. Both now read the element through the bindless heap's
uniform texel buffers (set 2, binding 3) and write it through its storage texel buffers (binding 4), at the slot the
per-draw table holds for texture n + min(index, N - 1) (`resources::split_storage_texture_arrays`,
`air_texarray_load`), as written image arrays already were. The plugin gives a texture buffer bound per draw a heap slot
(`nvmtl_bl_texel_slot`, its view at binding 3 and, when writable, 4), writes it into the table and drops it when the view
is destroyed.

**The translator's raw form and mixed-width elements of kept buffers, on the road.** A kept buffer the translator reads
and writes as more than one type is a word array whose stores it guards against byte offsets past 4 GiB
(`emit_raw_u32_addressable`: the store is made only when the offset, computed in 64 bits with each GEP index
sign-extended, is at most `UINT32_MAX - (size - 1)`, when one of its indices is wider than 32 bits); the frontend now
follows each kept pointer's offset in 64 bits the same way and guards the same stores. A kept array of structs of more
than one scalar width the translator types member by member: the plugin's forms say so (`NVMTL_AIR_NIR_ELEM_MIXED`, a
value an older frontend refuses as before), and the frontend reads and writes each value as itself, a 64-bit member as
one value. (With the plugin's opaque-pointer AIR, a buffer stored to as floats and float2s is typed `float`, not raw:
`r_kept_guarded` also reads half-words, which make it raw.)

**Null textures (after the 3.0.28 package, ABI version 9).** `air.get_null_texture_*` is lowered by the translator to a
placeholder: a float sampled image of the call's shape at the first texture binding its module leaves free when it
lowers the call (`default_null_image_of`, `allocate_default_texture_binding`), `is_null_texture` of it `true`, of an
argument `false`. In its bindless-all mode every sampled texture argument is read through the heap, so the only texture
bindings its module declares by then are read `texture_buffer` arguments, the first binding of each read texture array
and the placeholders of earlier shapes (measured offline on eight variants): the placeholder often lands on an
argument's own index, and reading it reads whatever is bound at that texture index (with `texture(0)` read and a null
2D texture, the placeholder is binding 32, `texture(0)` itself). The frontend now does the same when the request has
`NVMTL_AIR_NIR_NULL_TEXTURES` (which the plugin sets with a version-9 NVK and the bindless heap): one placeholder per
shape, in the order the entry's calls come, at the bindings that rule gives; neither reflection names them (the
translator's reflection is the metadata's). Still refused: a null `texture_buffer`, a null texture in a function with
argument buffers' textures (their bindings are not followed for this), and a run-time choice between a null texture and
another (as any choice of handles). Under the translator's development switch `NVMTL_NO_BINDLESS_ALL` its placeholders
would land elsewhere. Of the AIR cache's 71 functions with null textures, 58 also link visible functions MPS supplies
at pipeline creation (not in the cache) and the other 13 (VideoToolbox's composite, RenderBox's fixed fragments) need
their function constants: with each constant all 0 and all 1, 24 variants now translate on the road (their gates are
initializer-computed, so their reflections are not compared) and 15 are refused for other reasons. `tex_null` and
`tex_null_tb` (compute, `MUST_ROAD`) pass on both roads, and their offline reflections equal the translator's.

**SIMD-group and quad-group calls of the tile kernels (after 3.0.28).** QuartzCore's tile blur kernels use
`simd_shuffle_and_fill_down/up` with a cluster width, the quad-group builtins and the SIMD-group width as a call. The
frontend now lowers the four-operand shuffle and fill as the translator does (`air_calls/shuffle.rs`: the lanes in
clusters of the modulo, 0 taken as 1, a source past the cluster's end or before its start reading the fill value at the
wrapped lane), `air.get_simdgroup_size` as 32, `thread_index_in_quadgroup` as the lane masked to 3,
`quadgroup_index_in_threadgroup` as the local index shifted by 2, `threads_per_quadgroup` as 4 and
`quadgroups_per_threadgroup` as (threads per threadgroup + 3) / 4 (`collapse.rs` `LoadKernelGroupsPerThreadgroup`).

**Tile functions on the road (after 3.0.28).** A tile function (`NVMTL_TILE_SHADING=1`) runs as the translator's
rewrite of its AIR: a compute kernel whose colour attachments are `read_write` textures at 120 + A, dispatched once per
tile between two render-pass segments (`dispatchThreadsPerTile`). The rewrite was marked SPIR-V-only with the mesh,
object and stage-in rewrites; it is a compute kernel's AIR like any other and now asks the road as a kernel does (the
build line names the road). On the card the tile function changed nothing on either road: Metal asks only for
render-target usage of an attachment a tile function reads and writes, and the compute encoder gave a storage twin only
to a texture made with `ShaderWrite`, so the attachments were bound to the dummy. The attachments of that dispatch now
get their storage twins whatever their usage (`cb->_tileAttach`). The tile function itself is never a pipeline (its
implicit imageblock stays refused, the message now says the rewrite takes the road). A multisampled tile function stays
out of reach on both roads: the translator makes no library function of one that reads its samples in a loop (its
library lowering of `air.load.implicit_imageblock` takes the fourth operand, the sample index, as the data rate and
needs it constant; `air.get_imageblock_samples` it knows only inside its tile rewrite), so `newFunctionWithName` fails
before any pipeline; the frontend refuses that rewrite's `texture2d_ms` `read_write` attachments with its reason.

**From the cache's refusals, four more calls as the translator makes them (after 3.0.28).**
`air.mad_sat.s/u.i32` (a * b + c in 64 bits, clamped, narrowed: `lower_wide_multiply`; a vector or another width the
translator refuses, and so does the frontend); `air.gather_depth_2d` and `_2d_array` (component 0 through
`lower_gather_2d`, offsets as a gather's; a cube or a pixel-coordinate sampler stays refused); `depth2d_ms` and
`depth2d_ms_array` read by sample (`txf_ms`, the sample operand where `lower_read_depth` takes it, by the operand
count) and queried; and a write-only `texturecube`, which the translator makes a 2D-array image when it never samples
it by direction (`discovery.rs`) and writes at (x, y, face): the frontend does the same, the face where an array's layer
is. The translator has no array-size query of a depth texture (`air.get_array_size_depth_*`) and makes no function of
one; the frontend took it and now refuses it. A `read_write` or sampled cube read (the translator's sample at the
texel centre, at level 0 whatever the level operand), a written cube array and a written depth texture stay refused.

**rgb565 packing and a bias outside a fragment function (after 3.0.28).** `air.pack.unorm.rgb565` of a float3 or half3
(a resolve fragment of the cache packs with it) as `lower_pack_rgb565`: the vector widened to float, each component
NClamp(c, 0, 1) (NaN to 0) times 31, 63, 31, RoundEven, to uint, at bits 0, 5 and 11, ORed, the 16-bit result; the
unpack the translator has not, and it stays refused. A sample with a bias in a vertex or kernel function (Apple's GL
vertex functions do it) was refused: the translator samples it at level 0 with the bias dropped
(`push_image_sample_min_lod`, `push_image_sample_dref`), a minimum-LOD clamp then raising the level; so does the
frontend.

**Per-sample shading on the road's render path (fixed after 3.0.28).** `spirv_to_nir` marks a fragment module with a
`SampleId` or a `Sample`-decorated input in its interface as shaded per sample, and NVK then runs it once per sample
(`minSampleShading` 1). The frontend's NIR did not, so `[[sample_id]]` read 0 in one invocation per pixel and a
`[[sample_perspective]]` varying was interpolated once per pixel. It now marks both as `spirv_to_nir` does (found by
`tex_depth_ms`, whose setup draws each sample's depth through `[[sample_id]]`).

**Explicit imageblocks stay refused.** `imageblock_data` and `write_imageblock_slice_to_texture_2d` (MPS's Lanczos and
DoG kernels, CoreAnimation's variable blur, 7 in the cache and 3 of WindowServer's) are staged by the translator in a
workgroup array whose width, capacity and cell scale its IR analysis infers (`native/ir`: cross-coordinate cells, the
APV extent, `threads_per_threadgroup`, the lane scales, a non-zero byte field) and copied through its slice writer;
matching those inferences exactly is a port of that analysis, not done here.

### Tested (round 11)

| test | what | tolerance |
|---|---|---|
| r_oob_misaligned | r_oob's palette bound at offset 4, read there (each component bounds-checked), after a kernel wrote through unbound bindings | exact |
| r_dummy_rw | an unbound kept buffer and an unbound `texture_buffer` read 0 after a kernel wrote through unbound ones | exact |
| tex_tbarray | `texture_buffer` arrays read and written at run-time indices (now `MUST_ROAD`) | exact |
| r_kept_mixed | a kept array of structs of mixed widths: a ulong straddling the end reads 0, its store is dropped whole | exact |
| r_kept_guarded | a kept word array (raw form) stored to as floats, uints and float2s: past 4 GiB dropped, past the end dropped, a straddling float2 split | exact |
| tex_null, tex_null_tb | (after 3.0.28) the translator's null-texture placeholders, at an argument's own index and after a `texture_buffer` | exact |
| simd_fill | (after 3.0.28) shuffle and fill with a cluster width, the SIMD-group width as the modulo, a half4 form, the quad-group builtins | exact |
| r_tile | (after 3.0.28, `NVMTL_TILE_SHADING=1`) a tile function over 16x16 tiles after a draw into RGBA32Float, R32Float and BGRA8Unorm: red times setTileBytes' 2, the second attachment plus one, the third's red inverted; its compute pipelines on the road | exact |
| mad_sat, mad_sat_v | (after 3.0.28) `madsat` on i32, signed and unsigned, edge operands; the v4i32 form refused | exact |
| tex_gather_depth | (after 3.0.28) depth2d and depth2d_array gathers with and without offsets, clamped | exact |
| tex_depth_ms, tex_depth_asize | (after 3.0.28, plugin only) depth2d_ms and depth2d_ms_array drawn per sample, read by sample and queried; a depth array's size query refused | exact |
| tex_cube_write | (after 3.0.28) six faces of a half and a uint cube written, read back face by face, their sizes | exact |
| pack565, sample_bias_k | (after 3.0.28) rgb565 packing of float3 and half3 (NaN, infinities, out of range, half-way values); a kernel's bias sample at level 0, and at level 1 with min_lod_clamp(1) | exact |

`r_oob_misaligned`, `r_dummy_rw` and `tex_tbarray` fail on both roads with 3.0.27's plugin, NVK and translator
(`r11/oldbuild.sh`); `r_kept_mixed` and `r_kept_guarded` take the SPIR-V road there (refused). The translator's
`native_dynamic_texture_buffer_arrays_use_the_heap_texel_buffers` checks the heap routing.

- `sweep.py --reflect` over the AIR cache (`r11/sweeps.sh`, round 5's list): of 10,814 functions the frontend
  translates 5,893 (as round 10: none of the cache's functions has a run-time `texture_buffer` array, a guarded store or
  a mixed-width kept buffer), every reflection equal to the translator's (different 0, not reflected 0), the same
  functions and the same refusal reasons as round 10: a function constant read without its value 4,026, an argument
  index from one 572, a stage input under one 72, a texture argument under one 59, a `[[color(n)]]` input under one 27,
  implicit imageblocks 26, an output under one 24, a kernel's `stage_in` 17, `amplification_id` 14, an instance
  acceleration structure 13 (explicit imageblocks 7); the two MPS modules whose translator reflection does not finish
  stay crashes. 437 asked again with descriptor buffers, 409 then translate.
- WindowServer's functions on disk: 179 of 211 equal (as round 10; refused: implicit imageblocks 13, constants without
  values 9, stage inputs under them 5, explicit imageblocks 3, outputs under them 2); with each module's constants all 0
  and all 1, 12 equal and 14 not reflected (initializer-computed gates).
- On the card (`r11/final-runs.sh`, the development plugin, this tree's NVK and translator, `MESA_SHADER_CACHE_DISABLE=true`;
  the four fault counters 0 before and after every run, none new; WindowServer logged no GPU error): with
  `NVMTL_AIR_NIR=1` 122 pass twice and once with the first run's caches (114 on the road; `fc_refuse`, `fc_kernel_c`,
  `fc_kernel_none`, `fc_texture_none`, `r_primid` and `r_fcin_missing` take the SPIR-V road as they must; `ib_refuse`
  and `tex_pixborder` are refused by both), `grid2d_base` and `oob_kernel` skipped. With `NVMTL_AIR_NIR=0` 121 pass
  twice, `r_handlechoice` skipped as well. With `PLUGIN_RUN_CORRUPT=1` every test that dispatches or draws fails on
  both roads (the six that pass are those refusals). Compute with `NVMTL_COMPUTE_ROBUST=1`: 68 pass on each road. The
  fetch tests and `r_rog` with framebuffer fetch off pass on both roads and by copies; the pixel-coordinate tests and
  `tex_bicubic` without the hardware filter pass on both roads; the three argument-buffer tests 50 times from their
  setup pass 150 of 150 on each road; the attachments of the new and round-10 render tests are equal byte for byte on
  both roads (19 of 19); the `ws_marker` trio passes.
- The translator's tests (`r11/ttests.sh`, `--no-fail-fast`): 2,599 pass and 26 fail, exactly the 26 that 941c6185's
  tree fails (fixtures the public tree does not ship, the heap's set 2, two image shapes, the wrapper's literal `$HOME`
  path); the new one passes.
- Host: `test_air_nir_plugin.py`, `test_embedded_fast.py`, `test_a8_framebuffer_fetch.py`, `test_graphics_bindings.py`,
  `test_address_snapshot.py` and `test_opengl_perf.py` (their fixtures follow the write dummy, the texture-buffer table
  slots and the reused set's kept8 and null-descriptor key), `test_switch_registry.py`, `test_refusal_reasons.py`,
  `test_cgl_gld_guard.py`, `test_host_buffer_release.py`, `test_import_cache_limit.py`,
  `test_mem_unmap_no_double_free.py`, `test_nocopy_once.py`, `test_nvk_local_map.py`, `test_readonly_copyback.py`,
  `test_static_sampler_device.py`, `test_texrc.py`, `test_submission_copies.py`, `test_slot_handle_guard.py`,
  `test_surfin_zero_plugin.py`, `test_zink_subdata_stage.py` pass; `test_fetch_copy.py` skips (no glslangValidator);
  `test_nvk_nak_switch_key.py` fails as it fails at 941c6185 (the frontend's `NVMTL_AIR_NIR_DEBUG` and `_DUMP` reads
  are in neither its key table nor its exempt list).
- After 3.0.28, the sweeps again with the final NVK (`r11/sweeps3.sh`, `logs/r11/*rsweep-3*`): the AIR cache 5,910 of
  10,814 (17 more: the cube writers, the depth gathers, the multisampled depth fragments), every reflection equal
  (different 0, not reflected 0), the same two crashes; the refusals that are not a missing function-constant value
  went from 125 to 102 (gone: the depth gathers 5, written cubes 9 but one that also reads a sampled cube, multisampled
  depth 4, `thread_index_in_quadgroup` 4, which now stop at their constants, `mad_sat` 2). WindowServer's set unchanged
  (179 of 211; its 13 implicit imageblocks are tile functions, whose rewrite now takes the road), its constant variants
  12 equal and 14 not reflected as before.
- After 3.0.28 (`r11/final3-runs.sh`, the same set with the new tests, on the last build; the four fault counters 0
  before and after every run; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 133 pass twice and once with
  the first run's caches (123 on the road, the same six on the SPIR-V road as they must, four refused by both:
  `ib_refuse`, `tex_pixborder`, `mad_sat_v`, `tex_depth_asize`), `grid2d_base`, `oob_kernel` and `r_tile` (it needs
  `NVMTL_TILE_SHADING=1`) skipped; with `NVMTL_AIR_NIR=0` 132 pass twice, `r_handlechoice` skipped as well.
  `PLUGIN_RUN_CORRUPT=1`: every test that dispatches or draws fails on both roads, the eight refusals pass
  (`sample_bias_k` passed there at first: its check read the expected texels from the staging copy, which the
  corruption changes too; it now computes them, and fails corrupted on both roads). Compute with
  `NVMTL_COMPUTE_ROBUST=1` 79 pass on each road; fetch off and by copies, the pixel-coordinate set without the hardware
  filter and the argument-buffer tests 150 of 150 pass on both roads; the dumped attachments are equal on both roads (19
  of 19, and `r_tile`'s three with `NVMTL_TILE_SHADING=1`, where it passes on both); the `ws_marker` trio passes. With
  3.0.27's plugin and NVK (`TESTS=... r11/oldbuild.sh`) the road run fails `r_tile`, `mad_sat`, `tex_gather_depth`,
  `tex_depth_ms`, `tex_cube_write`, `pack565`, `sample_bias_k` (the SPIR-V road taken) and `tex_depth_asize` (the road
  taken), and the SPIR-V run fails `r_tile` (its attachments unchanged). `airrun` (NVK directly, without the plugin): 11
  pass, 52 refused, 0 fail; its request carries neither the plugin's unchecked-compute flag nor descriptor buffers, so
  since round 9 the frontend refuses there every kernel that indexes a buffer with a loaded value (`plugin_run` is the
  harness that runs them). The last cache sweep (`r11/sweeps4.sh`) was cut short when the Mac was shut down; the two
  functions the rgb565 and bias changes reach were checked offline instead (the GL vertex `__main` equal, the resolve
  fragment stopping at its constants).
  Host: `test_air_nir_plugin.py` (two new checks: the tile rewrite asks the road; the tile dispatch's attachments get
  twins; each fails without its change), `test_fence_wiring_plugin.py`, `test_no_category_shadowing.py` and the rest of
  the list above as before (`test_nvk_nak_switch_key.py` failing as at 941c6185). The translator is unchanged since
  3.0.28.
- Left: explicit imageblocks (the translator's cell staging), multisampled tile functions (the translator's library
  path), sampled and `read_write` cube reads and written cube arrays, null `texture_buffer`s and run-time choices of
  handles, a texture handle stored into a struct as an integer and read back in an inlined function (SceneKit's lighting
  fragments, 7 in the cache: the translator resolves it to an argument's heap entry), kernels' `stage_in` (the
  translator's rewrite from the pipeline's layout), raster order group ordering (no interlock in NVK), a kept buffer at an offset that is not a multiple of 4 (or
  of 8 for 64-bit elements).

## Constants left out, kept buffers decided by the frontend, cubes, choices of handles and a crash on the SPIR-V road (round 12)

Package: 3.0.30 holds the round (NVK's AIR-to-NIR ABI is version 10: the plugin and NVK change together).

Part A of round 12 (3.0.29, the desktop since its boot at 17:06:56Z, read only): the installed files are the signed
03d3da2c package's; the four counters 0; no Xid, channel recovery, device loss or "AIR to NIR off in", no fallback
list; WindowServer's crash marker set at 17:07:09Z and cleared after 60 s, no GPU error. The SPIR-V road took
WindowServer 3 of 128 render pipelines (2 of 64 at 17:07:58Z), SecurityAgent 2 of 32, iconservicesagent 1 of 256
(the counts are logged at powers of two). Release builds write no line that names a pipeline's reason, and
WindowServer's caches are its own; offline, the two that account for them: CoreAnimation's `fixed_vert_*_gen` vertex
functions (paired with `fixed_frag_lpf_cpf`) read function constants CoreAnimation leaves unset (`fc_texcoord_count0/1`,
`fc_base_color` in some sets), which the frontend refused, and RenderBox's `primitive_custom_vertex/fragment` in
iconservicesagent had no AIR at reflection (17:07:58Z and 17:08:24Z), which keeps a pipeline off the road. Of 324
nir1 entries since the boot 63 are refusals, every one the descriptor retry's first request. One crash, at 17:25:10Z
(below); the shutdown-stall report of 17:06:35Z is the restart's, as at every earlier restart.

**System Information crashed in NAK on the SPIR-V road (not found, not fixed).** `com.apple.SystemProfiler` died
13 s after its launch with a bad access at address 0 in `nak_rs::legalize::cse_block_imm_copies` (the fork's immcse
pass, `nvk/nvk-macos.patch`, b72), called from `vk_common_CreateGraphicsPipelines` for `nvmtl_vk_pipeline_create_rt`:
a CoreAnimation pipeline (`CA::OGL::MetalContext::create_pipeline_state`) on the SPIR-V road. The disassembly shows
`Op::srcs_as_slice` returning a NULL pointer with 5 sources: the instruction's 16-byte `Op` (its tag and its `Box`)
was all zero. NAK's IR is safe Rust, the pass has no unwrap, and nothing in it can make a zero `Op`: memory NAK owned
had been zeroed. At that instant the fc warm-up's thread 6 was in `_nanov2_free` → `bzero` (the allocator's
zero-on-free) dropping a translator `TirBlock`, which points to one nano block with two owners: something in that
process freed a block twice or wrote past one earlier. Not reproduced: CoreAnimation's own pipelines
(`fixed_vert_lpf_gen` with the 34 recorded `fixed_frag_lpf_cpf` sets, RenderBox's primitive pairs with theirs, 1 to 8
threads at once, a fresh private cache seeded with the user's `.fcwarm.v1` so the warm-up's translations, take-overs
and joins and the fc1 writes race the NAK compiles: `r12/crash/qcpipes.m`) and CARenderer (`ca_probe2.m`), with the nano
allocator 14 times, with the scalable zone and `MallocErrorAbort=1`, with MallocScribble and guard edges, with the ASan
runtime injected (its allocator reports any double or invalid free, from any code), and with an ASan-built plugin and
an ASan-built NVK (`out/nvk-build/mesa/build-asan`: all of NVK's and NIR's C code; NAK's and the translator's Rust are
covered by the allocator only), plus every plugin_run test on both roads on those ASan builds: no crash, no malloc
error, no ASan report, the counters 0. The code that runs on those paths was read for an ownership slip and none was
found (the translator's outputs, cache-file buffers, the warm-up's jobs and take-or-join, the single-flight table,
`gTranslateFailures`, runtime `setenv`). No earlier crash report of the owner's has our libraries in its faulting thread.
A compile crash in an ordinary app would repeat at every launch today (the fallback list takes GPU faults, the crash
marker only WindowServer); a per-process marker around road compiles would not have covered this one, a SPIR-V-road
compile with no road to fall back to, so none was added. Since this round CoreAnimation's `fixed_*` pipelines take the
road (below), which takes the SPIR-V road and its warm-up out of that path.

**A function constant the request does not give reads 0, as the translator reads it.** The translator's
specialization leaves such a constant undef (`fc_air_specialize.rs`), its module declares it a Private variable with
an `OpConstantNull` initializer, and the static initializer it runs at the entry reads that 0;
`is_function_constant_defined` of it is false (`integer_simd.rs`). The frontend refused every function that read one
or a value computed from one; it now gives the global a zero initializer before it runs the static initializer, so
the predicates and gates computed from it are known as the translator's module computes them. The request carries
every constant the function was made with, the same set the translator specializes. Over CoreAnimation's and
RenderBox's recorded constant sets (`r12/b1/ca-fc.txt`, the vertex functions given their fragments' sets) the 35
refusals are gone (they translate; their reflections stay the translator's where a gate is computed by the static
initializer), 119 reflections equal as before, none different. `r_fcin_missing`, `fc_refuse`, `fc_kernel_c`,
`fc_kernel_none` and `fc_texture_none`, which had to be refused, take the road and check the translator's values.

**Kept buffers the frontend is sure of (ABI version 10, `NVMTL_AIR_NIR_KEPT_SELF`).** Without the translator's
module, the frontend decides which buffers the translator's wrapper keeps as descriptors when its rule
(`buffer_addresses.rs` `kept_roots`) is sure to give the same answer on the module as the request gives it: an
unsized device buffer whose pointers reach only GEPs of the argument itself, casts, loads and stores as the address,
nothing stored through it and every load of 32-bit components; kept when such a GEP's first index (the runtime
array's) is computed from a load through a buffer and its elements are bytes or one 32-bit type (read as with
`NVMTL_AIR_NIR_DESCRIPTORS`, element bits 32, no guarded store), not kept when every access is a field of the first
element. Anything else is refused with `descriptor_wanted` and the plugin asks the translator's module as before.
`airsweep` compares every such decision with the translator's lowered module (`KSELF` lines). Over the AIR cache:
3 decided, 3 the same, 0 different, of 433 functions asked about (the first rule decided one wrongly, RenderBox's
`lightfield_frag`, whose block the translator types without a runtime array; the first-index and element-type
conditions came from it). The rule decides little: most of the asked buffers are typed or used in ways only the
translator's module settles (structures indexed inside a member array, byte and half loads, pointers through phis and
calls), and those keep the retry. The road's translation of the decided ones, the first request against the first
request, the translator's module, its lowering and the second request: `bufferFragment2DDepth` 0.38 ms against
3.12 ms, `lightfield_frag` 0.99 ms against 15.87 ms (`AIRSWEEP_TIME=1`, 5 runs each; NAK's compile is the same either
way).

**Cubes read and written by texel.** A `read_write` `texturecube` is a 2D-array image read and written at
(x, y, face), as the translator makes a cube it never samples by direction (`discovery.rs`), as round 11's write-only
ones; a written or `read_write` `texturecube_array` stays a cube-array storage image at (x, y, slice * 6 + face)
(`combine_cube_array_layer`), its size (width, height, cubes). A sampled `texturecube` read by texel stays refused:
the SPIR-V road reads it through a 2D-array view of the heap's cube view and gets 0 (`tex_cube_rd`, measured: 0 for
0.478).

**Run-time choices of texture handles and null `texture_buffer`s.** A select or a phi of texture arguments and null
placeholders is a choice: every call made on it is made on each arm and the results chosen by the arm's index, as
the translator lowers it (`selected_load.rs`, `query_select.rs`: both fetches, then `OpSelect`); `is_null_texture` of a
choice is false, as the translator's (`OpCopyObject false`); a write or an atomic through one stays refused. A null
`texture_buffer` is a uniform texel buffer placeholder at the first free texture binding, as the translator's; nothing
is bound there, so it reads the plugin's zero dummy and its width is the dummy's (64).

**A texture handle held as an integer (SceneKit).** SceneKit's lighting fragments store a texture handle into a
structure as an integer (`VFXShaderLightingContribution`: `ptrtoint`, `store i64`); once SROA has removed the
structure the call reads the argument itself and the integer is left unused, which the frontend refused. It now
leaves it unused; the translator reads the argument's heap entry. The AIR cache's eight such functions (seven
`commonprofile_frag*`, `avt_composite_debug_fragment`) translate with reflections equal to the translator's; 3.0.29's
NVK refuses all eight (`r12/b7/check-b7.sh`). Apple's compiler removes the pattern from any MSL or hand-written LLVM
text this harness can build (`metal -c` of a `.ll` too), so the check is offline.

**Multisampled tile functions (translator).** The translator's library lowering of `air.load/store.implicit_imageblock`
took the fourth operand for the data rate and required it constant; a tile function that reads its samples in a loop
gives the rate third and the sample index fourth, at run time (`i32 2, i16 %s`), and `air.get_imageblock_samples` was an
unknown intrinsic there, so `newFunctionWithName` failed on both roads. The library function is never dispatched (a tile
pipeline runs the tile rewrite, `native/tile_imageblock.rs`, which reads the pass's samples): with a run-time sample index
the rate is the third operand and the sample the placeholder plane's layer, and the sample count reads 1; a constant
fourth operand is read as before. The function and its 4-sample tile pipeline are made on both roads (`r_tile_ms`). Its
dispatch over multisampled attachments is not tested here (the harness draws single-sample passes), and the rewrite's
`texture2d_ms` `read_write` attachments stay refused on the road, so that kernel takes the SPIR-V road.

**Left refused, with the reason.** Explicit imageblocks (the translator's cell analysis and staging, not ported); kernels
with `stage_in` (the translator reads the pipeline's stage-input layout, formats, step functions and index buffers
through `nvmtl_translate_set_kernel_stage_in`, not ported); a sampled cube read by texel (the SPIR-V road reads 0);
the rewrite's multisampled tile attachments; RenderBox's `primitive_custom_*` without AIR (its cause not found:
neither the linked path nor the A8 or amplification variants explains both stages at once).

### Tested (round 12)

| test | what | tolerance |
|---|---|---|
| r_fcopt, r_fcopt_gen | an optional constant never given: read straight (0), through `is_function_constant_defined` (false) and in a computed predicate of a stage input and a varying, false and true | 1e-4 |
| r_fcin_missing, fc_refuse, fc_kernel_c, fc_kernel_none, fc_texture_none | constants left out, refused until round 12, on the road with the translator's values | 1e-4 / exact |
| tex_cube_rwk, tex_cube_arrw | a `read_write` R32Uint cube read and written back; a written RGBA16Float cube array of two cubes; their sizes | exact |
| tex_cube_rd | a sampled cube read by texel: refused (the SPIR-V road reads 0) | - |
| tex_choice, tex_choice_null, tex_null_tbuf | a select of two textures by data; a phi of a null texture and an argument (reads, `is_null_texture`, width); a null `texture_buffer` | exact |
| r_tile_ms | (`NVMTL_TILE_SHADING=1`) a multisampled tile function looping over its samples and its 4-sample tile pipeline made | 1e-6 |
| translator: native_multisampled_tile_function_reads_its_samples_in_a_loop | the library function translates | - |

Each new plugin_run test fails with 3.0.29's NVK (the SPIR-V road taken where the road must take it; `r_tile_ms` with
3.0.29's translator, where `newFunctionWithName` gives nothing).

- `sweep.py --reflect` over the AIR cache (`r12/sweeps.sh`: round 5's list, the final NVK and this round's translator):
  of 10,814 functions the frontend translates 5,919 (5,910 after round 11), every reflection equal to the translator's
  (different 0, not reflected 0), the same two MPS modules crashing the translator's reflection. Kept buffers: 433
  functions asked about, 3 decided by the frontend (all as the translator's module), 406 translate after the retry,
  27 refused after it; no kept buffer left unasked. The refusals that are not a missing function-constant value went
  from 102 to 92: implicit imageblocks 26, a kernel's `stage_in` 17, `amplification_id` 14, an instance acceleration
  structure 13, explicit imageblocks 7, visible function tables 4, a `[[stencil]]` output 2, the rgb unpack 2, and
  single ones. WindowServer's functions on disk: 179 of 211 equal (as round 11), their constant variants 12 equal and
  14 not reflected as before.
- On the card (`r12/final-runs.sh`, then `r12/final-runs2.sh`: the development plugin, this tree's NVK, this round's
  translator through `PLUGIN_RUN_INSTALLED=r12/inst`, `MESA_SHADER_CACHE_DISABLE=true`; the four fault counters 0
  before and after every run; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 141 pass twice and once with
  the first run's caches (135 on the road; `tex_cube_rd` and `r_primid` take the SPIR-V road as they must; `ib_refuse`,
  `tex_pixborder`, `mad_sat_v` and `tex_depth_asize` are refused by both), `grid2d_base`, `oob_kernel`, `r_tile` and
  `r_tile_ms` skipped (the two tile tests need `NVMTL_TILE_SHADING=1`); with `NVMTL_AIR_NIR=0` 140 pass twice,
  `r_handlechoice` skipped as well. (The first road, SPIR-V and warm runs were made again, `final-runs2.sh`, after
  `r_tile_ms` was given that opt-in: it had run without it and failed for want of it.) `PLUGIN_RUN_CORRUPT=1`: every
  test that dispatches or draws fails on both roads, the five refusals pass. Compute with `NVMTL_COMPUTE_ROBUST=1`: 85
  pass on each road. Framebuffer fetch off and by copies 4 of 4, the pixel-coordinate tests without the hardware
  filter 8 of 8, the argument-buffer tests 50 times each 150 of 150, on each road; the dumped attachments of the
  tessellation, kept-buffer and other round-10/11 render tests are equal on both roads (19 of 19), and with
  `NVMTL_TILE_SHADING=1` `r_tile` and `r_tile_ms` pass on both roads with equal attachments (4 of 4); the `ws_marker`
  trio passes. `airrun` (NVK directly): 7 pass, 56 refused, 0 fail (the four constant tests are refused there now: its
  request gives no function-constant values). On AddressSanitizer builds of 03d3da2c's plugin and NVK (`r12/run-asan.sh`):
  133 pass on the road and 132 on the SPIR-V road (the round-11 set), no ASan report.
- The translator's tests (`r12/ttests.sh`, `--no-fail-fast`): 2,600 pass and 26 fail, exactly the 26 that round 11's
  tree fails; the new one passes.
- Host: `test_air_nir_plugin.py`, `test_switch_registry.py` and `test_refusal_reasons.py` pass;
  `test_nvk_nak_switch_key.py` fails as at 03d3da2c (the frontend's `NVMTL_AIR_NIR_DEBUG`, `_DUMP` and `_DUMP_FC`
  reads are in neither its key table nor its exempt list; the kept-buffer decision's diagnostic is one more
  `NVMTL_AIR_NIR_DEBUG` read).
- Left: explicit imageblocks; kernels' `stage_in`; a sampled cube read by texel (and the SPIR-V road's 0 there); the
  multisampled tile rewrite's attachments on the road and its dispatch over multisampled attachments in a test; the
  kept-buffer decisions the frontend is not sure of (430 of 433 in the cache); RenderBox's `primitive_custom_*` without
  AIR; the System Information crash on 3.0.29; raster order group ordering (no interlock in NVK); a kept buffer at an
  offset that is not a multiple of 4 (or of 8 for 64-bit elements).

## Gates, the warm-up on the road, the safe start, linked functions, stage-in kernels, GL programs, stencil, A8 and multisampled tiles (round 13)

Packages: 3.0.31 (checkpoint, items 2 and 3) and 3.0.32 (the round). NVK's AIR-to-NIR ABI is version 11: the plugin and
NVK change together.

Part A (3.0.30, the desktop since its boot at 20:00:50Z, read only): the four counters 0; no Xid, channel recovery,
device loss or "AIR to NIR off in"; no crash report since the boot. WindowServer 128 render pipelines and its compute
kernels on the road, none on the SPIR-V road. Two other processes had SPIR-V pipelines: SecurityAgent 2 of 32 (as on
3.0.26 and 3.0.29; its caches are not the user's), and iconservicesagent 1 of 256, RenderBox's `primitive_custom_*`
"no AIR at reflection" (found this round, below).

**A function-constant gate is the translator's reflection's value.** The translator's reflection of a function with
constants reads the text its specialization makes (`fc_air_specialize.rs`: each given constant's initializer;
`is_function_constant_defined` of a given one becomes `icmp eq i32 0, 0`) and rewrites the gates by the values
`meta/globals.rs` `static_init_int_global_values` finds in that text: each static initializer's lines in text order as
one straight line (a branch, a switch and a phi are not followed, a phi's value is not known), a value it cannot work
out unknown, a global stored with an unknown value unknown at the end, `is_function_constant_defined` false of a
constant not given. The frontend refused to reflect such a function whenever the initializer had a branch or read
whether a given constant is defined (24 reflections at 3.0.30's boot came from the translator so). It now runs a line
for line port of that evaluation over the request's own text (`air_tx_*`): a gate is the translator's value where it
equals the function's own (LLVM's evaluation of the initializers, which the shader keeps), stays a gate where the
translator does not know it (its module computes the value at its entry as the frontend's shader does), and the
translator's reflection is asked for only where the two know different values (none found). A bitcode request, a
specialization the translator refuses, or a global whose name the text quotes keeps round 12's rule. Over
CoreAnimation's and RenderBox's recorded sets 193 of 193 reflections equal the translator's (119 before, 74 not
reflected), WindowServer's 26 constant variants 26 of 26 (12 before).

**The function-constant warm-up on the road.** The road's entries of a function made with constants (a pipeline
stage's NIR, `nir1`, and its reflection, `nrf1`) are recorded beside the cache when making one took
`NVMTL_FCWARM_RECORD_MS` or more (`.nirwarm.v1`: the AIR text's digest, the kind, the entry's key as made), as the
SPIR-V road records its slow sets (`.fcwarm.v1`). The first time a process asks the road for an entry of that AIR
text, every recorded sibling whose entry is not on disk is made in the background, on the SPIR-V warm-up's two workers
and queue (`nvmtl_fcwarm_enqueue`), by the same code from the same key (the request rebuilt from it with this NVK's and
LLVM's identity), so the entry is the one a live miss writes; a caller finds it, joins one a worker is making (at most
`NVMTL_FCWARM_JOIN_MS`) or takes over one no worker has started, as on the SPIR-V road. A function the road does not
take has its SPIR-V warmed as before; the road's descriptor retry warms no SPIR-V (`g_fcwarm_quiet`). A recorded set
whose making killed a process (below) is not made in the background again.

**The safe start.** (a) The road is the only translation of every pipeline it takes but one kind, measured with
`PLUGIN_RUN_NO_SPIRV=1` (every road pipeline fails whose functions' SPIR-V was made): 21 of the 152 tests on the road
make SPIR-V, all because a buffer is indexed with data (the descriptor retry reads the translator's module, and holds
back the reflection at `newFunctionWithName:`). The other two kinds found at checkpoint 1 are gone this round (below):
a function calling linked visible functions, and a kernel with `[[stage_in]]`. (b) A crash while a pipeline is made, in any process: every pipeline is made behind a marker file, set before and
removed after, on the road (the frontend's translation of its functions, their reflection at `newFunctionWithName:`,
NVK's compile, the warm-up's jobs) and on the SPIR-V road (the translation it needs, NVK's compile), named by this
plugin build, the pipeline (its functions' AIR digests, entries and constants), the road, the boot and the process, in
`.airnir-compile/` of the shader-cache folder (a sandboxed app has its own). A marker whose process is gone was left by
a process that died making that pipeline: from then on, in every process of this build sharing the folder, a pipeline
whose road marker was left takes the SPIR-V road (a function whose reflection left one is made with the translator),
one whose SPIR-V marker was left takes the road where the road takes it, and each says so once; markers of other builds
are removed. (c) The global safe start: boot argument `nvairnir=0`, read once when the accelerator starts
(`nvrm-accel.cpp`, as `nvzink` is) and published on it (`NVAccelAirNir` false), which the plugin reads from the
accelerator it opens in every process, a sandboxed one included: the road is off everywhere. `NVMTL_AIR_NIR=0` in the
settings file stays the other way. Registered as an escape (since 3.0.32, review 3.2).

**Linked functions without the translator.** A function that names visible functions is deferred to its pipeline's
link at once by `newFunctionWithName:` too (as `newFunctionWithName:constantValues:` deferred it; neither road can make it
before the link, and the translator's attempt failed and deferred it the same way), and `nvmtl_link_stage` makes the
linked function as `newFunctionWithName:` makes one: the frontend's reflection of the linked text, its SPIR-V only when
something needs it (`nvmtl_function_spirv` through `nvmtl_translate_link_cached` with the link's constants). The
reflection check (`NVMTL_AIR_NIR_REFL_CHECK=1`) covers linked functions now: equal for `r_linksamp`, `r_linkpix` and
`vis_k`. The link itself (`nvmtl_link_visible`, the translator's AIR-to-AIR linker) still runs.

**A stage-in kernel's reflection (`NVMTL_AIR_NIR_REFLECT_ONLY`).** `newFunctionWithName:` makes a kernel with
`[[stage_in]]` members before any pipeline gives a layout, so the translator ran for its reflection. With the flag (the
plugin's reflection request and airsweep's, kept out of the cache keys) such a member reads 0 and the function is
reflected as the translator reflects it without a layout: a `KernelStageInput` binding per member at the buffer index
`meta::stage_input_bindings` gives (the first no buffer argument's slot and no earlier member takes), a storage-buffer
descriptor there, read only, unbounded, the member's location and type name (`reflect::from_kernel`). The result is
marked `NVMTL_AIR_NIR_RES_NO_PIPELINE` and no kernel NIR is kept of it. The cache's 17 stage-in kernels: 4 reflected,
equal; 13 refused for a member under a function constant the sweep gives no value of.

**A fragment's `[[viewport_array_index]]`.** The translator reads it as a flat uint Input with BuiltIn ViewportIndex,
converted to the argument's type; spirv_to_nir makes that a flat shader input at `VARYING_SLOT_VIEWPORT`, and so does the
frontend now. The plugin draws with one viewport (`setViewports:count:` keeps the first), so the test reads 0. The
cache's one such function: reflection equal.

**GL programs and their uniform-buffer variant.** A stage whose read-only constant buffer Apple's GL compiler names
`vs_uniform_buffer`, `fs_uniform_buffer` or `ANGLE_userUniforms` took the SPIR-V road, which makes a second pipeline of
it: the translator's wrapper (`uniform_cbuf.rs`) promotes that buffer, every read a 32-bit word at a known offset, to a
uniform buffer at binding 641 of the stage's set, and the draw takes that pipeline when the bound buffer holds the bytes
it reads (`nvmtl_uniform_cbuf_pick`). With a version-11 NVK such a pipeline takes the road and the road makes the same
second pipeline: each GL stage is made again with `NVMTL_AIR_NIR_GL_UNIFORM` (`request.gl_uniform_buffer`), where the
frontend reads every 32-bit load of the buffer at an offset known when the shader is made from that uniform buffer
(`result.gl_uniform_extent` bytes, at most 64 KiB) and refuses anything else; the variant has the GL uniform layout and
the draw picks it the same way (`nvmtl_vk_pipeline_gl_uniform_nir`). Both pipelines read the same bytes, so a variant
that differs from the translator's (made where the translator's promotion declines, or the other way round) differs
only in speed; the two decisions were not compared function by function. Over the cache's 397 GL functions: every
reflection equal; of the 274 GL stages the sweep finds without a descriptor retry, 265 get the variant and 9 are refused
because they do not read the buffer.

**`[[amplification_id]]` and `[[amplification_count]]`.** The translator reads the count as its
`vertex_amplification_count`, 1 unless the plugin asks for a multiview variant, and the id as the constant 0 then
(`stage_input/mod.rs`); the plugin takes no amplified pipeline on the road. The frontend reads them as those constants,
in vertex and fragment functions (a post-tessellation function's stay refused). 14 cache functions read the id: 1
translates now with its reflection equal, 13 are refused for constants the sweep does not give.

**`[[stencil]]` export (version 11).** NVIDIA GPUs cannot export stencil. The translator lowers it to an `OpKill` at
each return unless the value has the bit pushed at offset 160 or no bit is pushed (`native/stencil_export.rs`), and the
plugin replays the draw once with 0 and once per write-mask bit (`NVMTL_SEMU_DRAW`). The frontend does the same
(`NVMTL_AIR_NIR_STENCIL_EMU`, `terminate_if`, `NVMTL_AIR_NIR_FS_STENCIL_EMU`) and the road's pipeline gets the same push
range and replay. The translator lowers it only in a module without push constants of its own (a fragment's are the
sample positions, which the frontend does not read). The cache's 2 `[[stencil]]` functions: reflections equal.

**A8Unorm attachments (version 11).** Vulkan's R8 image holds Metal's alpha in its red lane, and the SPIR-V road's
fragment stage is the translator's A8 variant: a 32-bit float4 output to such an attachment, not a dual source's
second, stores its alpha in every lane (`a8_splat_alpha`; a half4 is widened first). The request names the attachments
(`a8_targets`, version 8's reserved word), the frontend splats the same outputs, a `[[color(n)]]` read of one stays
refused, and the fragment's entry is keyed by the mask.

**RenderBox's `primitive_custom_*` "no AIR at reflection" (iconservicesagent's SPIR-V pipeline).** Found: the draw-time
variant of a road pipeline whose fragment calls linked visible functions, drawn with argument samplers bound with pixel
coordinates. The road's variant took only pipelines whose stages were the descriptor's own functions; RenderBox's are
the linked stages, so the translator's variant was made from two new functions holding only its SPIR-V, whose
reflection had no AIR and whose pipeline took the SPIR-V road. `r_linkpix` reproduces the three log lines with 3.0.30's
plugin. The road's variant now takes linked stages too (their copies carry the linked AIR, and the variant's descriptor
has no linked functions, so nothing is linked again).

**Kernels with `[[stage_in]]` (version 11).** The SPIR-V road translates a kernel made with a stage-input layout with the
layout given to the translator (`nvmtl_translate_set_kernel_stage_in`), which reads each member in
`load_stage_in_attribute` (`passes/resources/collapse.rs`): the attribute of the member's location and the layout of its
buffer, the element 0 (step constant) or the thread's grid position x or y with the dispatch base over the step rate,
32-bit words at `element * stride / 4 + offset / 4`, converted from float, int and uint of 1 to 4 components, half2,
half4 and uchar4 normalized (a missing lane 0, a missing fourth 1); any other format or step function, a layout not
4-byte aligned, or a format of the other class than the member's is refused. The request carries the same words
(`NVMTL_AIR_NIR_STAGE_IN`) and the frontend reads the members the same way through the buffers' addresses; a kernel with
buffer robustness keeps the SPIR-V road. The stage-in function makes no SPIR-V on the road until something needs it.
Its reflection at `newFunctionWithName:` has no layout yet and still comes from the translator.

**The multisampled tile rewrite's attachments.** The translator's tile rewrite of a multisampled tile function reads
and writes the pass's attachments as `read_write texture2d_ms` at 120 + n, which the translator makes multisampled
storage images read and written with Sample; the frontend binds them so and reads and writes them by sample. A
4-sample tile dispatch now runs in a test (`r_tile_ms_dispatch`: the attachment resolved, the same bytes on both roads).

**Left, with the reason.**
- Kept buffers decided by the frontend (item 1): 433 cache functions ask (283 where the translator keeps none, 148 where
  it keeps some, 2 its module could not be read), 3 decided. What decides them is the translator's emission, not the
  AIR: SceneKit's tessellation vertex functions (222) index buffers by loop counters, which are `OpPhi` in its
  structured emission and Function variables (data) in its relooper fallback; GL programs (125) keep values in local
  variables and pass pointers to internal functions, which its inliner and its typing of sized byte buffers settle
  (a sized `uchar` buffer typed `struct { float[] }` from its loads); CoreAnimation's sized struct buffers are typed by
  their metadata only when their size matches (`infer_metadata_buffer_pointees`). An exact decision needs those
  (`emit_tiers.rs`, `owned_cfg.rs`, `relooper.rs`, `inline.rs`, the pointee inference in `native/ir`) ported; until
  then they keep the retry, which reads the translator's module (from the SPIR-V cache after the first time).
- A sampled cube read by texel (item 6): the SPIR-V road still reads 0 (`tex_cube_rd`; the never-direction-sampled
  cube is a 2D-array image at the heap slot holding the cube's cube view). The fix the specification asks for needs a
  2D-array view of every cube at a heap binding of its own (the plugin: a sixth heap binding written for every slot,
  the 2D-array dummy where no cube is), the translator's and the frontend's reads of such a cube moved to it; not done,
  for one cache function, so as not to change the desktop's heap at the end of the round.
- Explicit imageblocks (item 4: CoreAnimation's variable blur, MPS Lanczos and DoG, 7 cache functions): the
  translator's cell analysis (`native/ir/parse.rs` APV dimensions, cross-coordinate cells, cell and lane scales from the
  static initializers) and its staging and slice writer (`native/emitter/body/calls.rs`) are not ported.
- The other SPIR-V-only rewrites (item 8): programmable sample positions (the frontend does not read
  `air.get_sample_position`, the translator's push-constant payload at 96), framebuffer fetch by copies
  (`NVMTL_FETCH_COPY=1` only), mesh and object stages, and amplified (multiview) pipelines.
- Instance acceleration structures (13 cache functions, VFX's DDGI) and visible function tables (4): NVK's ray queries
  exist (the RT cores, `hwrt/ttu-rq`, off unless `NVK_HWRT_QUERY=1`, and the package is built without it), and the
  translator lowers Metal's intersector to `SPV_KHR_ray_query`; the road would need the frontend to emit NIR's ray-query
  intrinsics exactly as `ray_intersection.rs` emits SPIR-V, and a table's dispatch as the translator's linker builds it.
  Not taken.

### Tested (round 13)

| test | what | tolerance |
|---|---|---|
| fc_gate_on, fc_gate_off, fc_gate_none | a buffer under a gate the static initializer computes from a constant and `is_function_constant_defined`: given above 2, given at most 2, not given; made without the translator (`NO_SPIRV`) | exact |
| warm-run.sh | a slow recorded constant set made in the background by a second process and served from the warm cache (on the road: `nir1`; with the road off: the SPIR-V warm-up), the recorded file's lines | - |
| crash-run.sh | a test process killed while it makes a kernel and a render pipeline on the road: the next run makes those on the SPIR-V road and says so, other constants of the same functions keep the road; the boot argument (through the development hook) turns the road off | - |
| r_amp | `[[amplification_id]]` and `[[amplification_count]]` in vertex and fragment stages of a pipeline that is not amplified | 1e-6 |
| r_stencil | a `[[stencil]]` export per pixel, the stencil attachment read back, emulated per bit on both roads | exact |
| r_a8 | an A8Unorm attachment beside an RGBA32Float one, a float4 and a half4 output | 1/255 |
| r_linkpix | `r_argpixel`'s samples with the nearest one in a linked visible function: the draw's pixel-sampler variant of linked stages on the road (its log line) | nearest 1e-6, linear 1/128 |
| stage_in_k | a kernel's `[[stage_in]]`: float3, half4, uint2, uchar4 normalized, int and float2 attributes from four buffers, stepped by x, by y over 2, by x over 3 and constant; made without the translator (`NO_SPIRV`) | exact |
| vis_k | a kernel calling a visible function from the compute descriptor's `linkedFunctions`, made without the translator (`NO_SPIRV`) | 1e-5 |
| r_vpidx | a fragment reading `[[viewport_array_index]]` (one viewport: 0) | 1e-6 |
| r_gluni | a GL program's vertex and fragment uniform buffers (`vs_uniform_buffer`, `fs_uniform_buffer`), the uniform-buffer variant made and drawn (its log line); with `NVMTL_UNIFORM_CBUF=0` the table reads | 1e-6 |
| r_tile_ms_dispatch | (`NVMTL_TILE_SHADING=1`) the multisampled tile function dispatched over a 4-sample pass, the attachment resolved | 1e-3 |

Each fails with 3.0.30's plugin and NVK (`w14/plugin-3030`, `w14/nvk-base.dylib`): `fc_gate_on` and `fc_gate_off`
(the translator run for their reflection; `fc_gate_none`, whose gate is false either way, passes there), `r_amp`,
`r_stencil`, `r_a8`, `stage_in_k`, `r_tile_ms_dispatch`, `r_vpidx` and `r_gluni` (the SPIR-V road taken where the road
must take it), `vis_k` (its SPIR-V made at the link), `warm-run.sh` (nothing recorded), `crash-run.sh` (no marker),
`r_linkpix` (the variant built from SPIR-V, with the three "no AIR at reflection" lines iconservicesagent logged).
`r_gluni` also fails with this round's NVK before the GL item (no variant on the road); `r_linksamp` and `r_linkpix`
fail with `PLUGIN_RUN_NO_SPIRV=1` on 3.0.30.

- `sweep.py --reflect` over the AIR cache (`w14/sweeps2.sh`: round 5's list, the round's last NVK, round 12's translator,
  unchanged this round; `AIRSWEEP_GL=1`): of 10,814 functions the frontend translates 5,927 (5,919 at 3.0.30), every
  reflection equal to the translator's (different 0, not reflected 0), the same two MPS modules timing out in the
  translator's reflection (SIGALRM). The refusals that are not a missing function-constant value went from 92 to 58:
  implicit imageblocks 26 (tile functions: the plugin runs the translator's rewrite of them, which takes the road),
  instance acceleration structures 13, explicit imageblocks 7, visible function tables 4, 64-component vectors 2 (MPS),
  the rgb565 unpack 2 and a null buffer pointer 2 (both refused by the translator too), a sampled cube read 1, a
  visible-function reference 1. Gone: `[[stage_in]]` 17 (4 reflected, 13 now refused only for a member under a
  function constant), `amplification_id` 14, `[[stencil]]` 2, the fragment viewport index 1. Kept buffers: 446 asked
  about, 4 decided by the frontend, 407 translate after the retry. GL stages: 265 of 274 get the uniform-buffer variant.
  WindowServer's functions on disk: 179 of 211 equal (32 refused: 13 implicit and 3 explicit imageblocks, the rest
  constants not given); their constant variants 26 of 26 (12 at 3.0.30); CoreAnimation's and RenderBox's recorded
  sets 193 of 193 (119 at 3.0.30).
- On the card (`w14/final-runs.sh`, `FINAL_DIR=w14/final2`: the development plugin and NVK at 28217ccd, round 12's
  translator through `PLUGIN_RUN_INSTALLED=r12/inst`, `MESA_SHADER_CACHE_DISABLE=true`; the four fault counters 0
  before and after every run; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 152 pass twice and once with the
  first run's caches (5 skipped: `grid2d_base`, `oob_kernel` and the three tile tests without `NVMTL_TILE_SHADING`);
  with `NVMTL_AIR_NIR=0` 151 pass twice (`r_handlechoice` skipped as well). `PLUGIN_RUN_CORRUPT=1`: every test that
  dispatches or draws fails on both roads, the five refusals pass. Compute with `NVMTL_COMPUTE_ROBUST=1`: 90 pass on each
  road. Framebuffer fetch off and by copies 4 of 4, the pixel-coordinate tests without the hardware filter 9 of 9, the
  argument-buffer tests 50 times each 150 of 150, on each road; the dumped attachments of the tessellation, kept-buffer,
  stencil, A8, amplification, linked, viewport and GL tests equal on both roads byte for byte, and with
  `NVMTL_TILE_SHADING=1` the three tile tests' (32 attachments in all); `r_gluni` with `NVMTL_UNIFORM_CBUF=0` on each
  road; `PLUGIN_RUN_NO_SPIRV=1`: the 7 tests that must be made without the translator pass, and of all the road's tests
  21 make SPIR-V (the kept-buffer retry); the `ws_marker` trio, `warm-run.sh` on each road and `crash-run.sh` pass.
  `airrun` (NVK directly): 7 pass, 59 refused (its requests give no constants, layouts or descriptors), 0 fail.
- The translator was not changed this round (its tests not run). Host: `test_air_nir_plugin.py` (63 ok, held to this
  round's structure), `test_switch_registry.py` and `test_refusal_reasons.py` pass; `test_nvk_nak_switch_key.py` fails
  as at 4d1f6ab7 (the frontend's `NVMTL_AIR_NIR_DEBUG`, `_DUMP` and `_DUMP_FC` reads, in neither its key table nor its
  exempt list).
- What the SPIR-V road is still needed for, before it can be only the safe start: the kept buffers the frontend does
  not decide (433 cache functions read the translator's module at their first pipeline: an exact rule needs the
  translator's emission tiers, relooper, inliner and pointee typing ported); the functions the road refuses (explicit
  imageblocks, among them CoreAnimation's variable blur in WindowServer; instance acceleration structures; visible
  function tables; 64-component vectors; a sampled cube read by texel; programmable sample positions; mesh and object
  stages; amplified pipelines; framebuffer fetch by copies); and the translator's AIR-to-AIR steps the road takes the
  output of (the visible-function link, the tile rewrite).

## The warm-up of road functions, the SPIR-V road's log line, cubes read by texel, pipelines without a fragment function (round 14)

Packages: 3.0.33 (checkpoint: items 1 and 3) and 3.0.34 (the round). NVK's AIR-to-NIR ABI is version 12: the plugin and
NVK change together. The translator changed (its capability bit 5).

Part A (3.0.32 on the desktop, 23:58Z to 00:20Z on 2026-11-29, read only): the four counters 0; no crash or hang report,
no Xid, channel recovery or device loss line, no WindowServer GPU line; WindowServer 128 render pipelines on the road and
0 on the SPIR-V road (00:07:13Z), NotificationCenter the same (00:15:57Z); no shader-cache file written in that window.

**Kept buffers stay the translator's answer (item 2, not done).** The kept-buffer retry is the main SPIR-V use left on
the main path. On the desktop's last boot it covered 80 functions. In the AIR cache it covers 495 asked functions. With
`PLUGIN_RUN_NO_SPIRV=1` it covers 21 of the road's tests. Only the translator's own rule ported exactly may replace it
(the owner, 2026-11-29). That rule (`buffer_addresses.rs kept_roots`) reads the SPIR-V the native emitter makes, and
every term of it depends on how that SPIR-V is made:
- whether a phi is an `OpPhi` or a Function variable of the CFG construction or the relooper;
- which helpers stay calls;
- each buffer's typing, the raw form included;
- the 96-id budget of `data_dependent`;
- the emission tier that succeeds.
Its exact port is the port of those parts of the emitter (about 35,000 lines behind the decision). It is planned as a
round of its own in `w16/item2-plan.md` (the parts by file and function, the check, two rounds). A rule of the road's
own (a superset of the translator's kept set) was built and measured this round and dropped: it is in no commit and no
package. The retry is as in 3.0.32, with one fix. The pre-pass did not read an argument that exists only under a
function constant (`{index, "air.function_constant", constant, kind, ...}`). So RenderBox's gradient fragments, whose
`[[buffer(3)]]` is a constant block or a device buffer of stops by a constant, never asked about the device one. Two of
iconservicesagent's recorded `primitive_gradient_fragment` sets read that buffer through its address on 3.0.32, where
the translator keeps it bounds-checked. They now take the retry. KEPT_SELF still decides the same 4 functions, the same
as the translator.

**The warm-up of a function the road takes (item 1).** On 3.0.32 a retry function made with constants had its frontend
reflection refused: the reflection request was refused for want of the kept buffers (`nrf1` "N"). So
`newFunctionWithName:constantValues:` translated it at once, and `nvmtl_fcwarm_kick` queued every recorded SPIR-V set of
it: 27 `primitive_gradient_fragment` variants in iconservicesagent, about 6 of them needed, and 4 in NotificationCenter.
The translator's reflection does not depend on the kept buffers: it is made before its wrapper lowers anything. Since
ABI version 12, with `NVMTL_AIR_NIR_REFLECT_ONLY`, a function refused only for want of them is reflected all the same:
the buffers are read through the table in that result, `descriptor_wanted` is written, and it is marked
`NVMTL_AIR_NIR_RES_NO_PIPELINE`. The function is then made without the translator. When one of its pipelines needs its
SPIR-V (the retry's module), that translation queues none of its siblings' SPIR-V (`g_fcwarm_quiet` in
`nvmtl_function_spirv`); the warm-up of a function the road takes is the road's (`nvmtl_nirwarm_kick`). A function the
road refuses is translated at `newFunctionWithName:` and warmed on the SPIR-V road, as before.

**Every SPIR-V pipeline says why (item 3).** A pipeline or function that goes to the SPIR-V road while the road is on
writes one line to the system log at the default level, release builds included, in the style of the "AIR to NIR ON"
line: `NullMoth: SPIR-V road in <process>: <stage or pipeline> <function>: <why>`. The reason is the frontend's
refusal, or the plugin's: made with the translator at `newFunctionWithName:`, its SPIR-V made after the road took it,
or a pipeline-level reason. There is at most one line per function per process (up to 4096 functions), and no shader
data. SecurityAgent's two SPIR-V pipelines, whose caches belong to `_securityagent`, will name themselves at the next
boot. Checked with the signed 3.0.33 release plugin.

**A sampled cube read by texel, on both roads (item 5).** `texturecube::read(coord, face, lod)` of a sampled cube read
0 on the SPIR-V road: the translator declared a cube it never samples by direction a 2D-array image (`discovery.rs`),
and the heap's slot holds the texture's cube view. The road refused it. Both roads now sample it at the texel's centre:
- the direction of face's (s, t) = ((2x + 1) / w - 1, (2y + 1) / h - 1), with the size at the read's level;
- that level explicit;
- through the bindless heap's last sampler slot (2047, `NVMTL_AIR_NIR_READ_SAMPLER_SLOT`,
  `reflect::BINDLESS_READ_SAMPLER_SLOT`). The plugin keeps that slot for a read sampler: nearest filters, nearest
  level, clamp to edge, every level. It is never given to an argument-buffer sampler.
That sample picks the texel and the level a read picks, in every format. No cube's descriptor changes. The translator
takes it with its capability bit 5 (cache tag `-cr1`), `TransformOptions::cube_read_sampler`, `discovery.rs` keeps such
a cube a cube, and `fetch_coord.rs cube_fetch_as_center_sample` reads the read's level. The frontend takes it with
`NVMTL_AIR_NIR_CUBE_READ`. It is off with the heap's sampler binding (`NVMTL_NO_ARGBUF_SAMPLERS=1`).

**The plugin's SPIR-V-only constructs (item 6, in part).** Counted:

| construct | AIR cache | desktop at the last boot |
|---|---|---|
| amplification | 18 functions read `[[amplification_id]]` (VFX and RealityKit) | vertex amplification is off by default |
| programmable sample positions | 0 | - |
| framebuffer fetch by copies | only with `nvfetchcopy=1`, which the boot arguments do not set | - |
| mesh and object stages | 1 mesh function, 0 object | - |

Two cases now take the road:
- A descriptor that asks for amplification while the plugin does not amplify (`NVMTL_VERTEX_AMPLIFICATION` unset: no
  multiview pass). It keeps the ordinary stages on the SPIR-V road too (the id 0, the count 1), but was sent there
  anyway; now it takes the road.
- A pipeline with no fragment function. It took the SPIR-V road with its vertex function translated; now the road makes
  it from the vertex stage's NIR, with the same empty fragment module beside it (`nvmtl_vk_empty_fragment_spirv`).
Left: real multiview on the road, sample positions, fetch by copies, mesh and object stages (`w16/items-4-6-7-notes.md`
says what each needs).

**Left, with what they would take (items 4 and 7, `w16/items-4-6-7-notes.md`).**
- Explicit imageblocks (7 cache kernels: CoreAnimation's variable blur in WindowServer, MPS's lanczos, dogConv). This
  needs the translator's cell inferences (`native/ir/mod.rs`), `float_imageblock.rs` (2,027 lines) with its slice
  writer, and a harness that dispatches imageblock kernels. They stay refused.
- The translator's AIR-to-AIR steps the road still consumes: the visible-function link (`linked_functions.rs`, 3,668
  lines, and `ift_runtime.rs`), the tile rewrite (`native/tile_imageblock.rs`, 334), the mesh lowering. Acceleration
  structures need NVK's ray queries, which are not turned on in the package.

### Tested (round 14)

| test | what | tolerance |
|---|---|---|
| kept-warm-run.sh, r_fckept_a, r_fckept_b | a fragment function made with constants that indexes a buffer with data, both sets recorded on the SPIR-V road; a second process on the road makes one: no translation at `newFunctionWithName:`, no recorded SPIR-V set queued, no fc1 entry but its retry's own | exact |
| spirv-log-run.sh | the SPIR-V road's line, once per function at the default level, three makings of r_primid and tex_cube_rd in one process (the signed 3.0.33 release plugin too) | - |
| tex_cube_rd | RGBA8Unorm, RGBA8Unorm_sRGB and R32Uint cubes read by texel at levels 0 and 1, against 2D arrays of the same bytes read by texel, and against the bytes | bit for bit |
| r_amp_off | r_amp's pipeline with `maxVertexAmplificationCount` 2 while the plugin does not amplify, on the road | 1e-6 |
| r_nofrag | a pipeline with no fragment function: a depth-only pass, the depth the vertex stage writes | 1e-5, both roads the same bytes |

Each fails with 3.0.32's plugin and NVK (`w16/plugin-3032`, `w16/nvk-3032base.dylib`): kept-warm-run.sh (the function
made with the translator, its recorded set queued and made: 2 fc1 entries), spirv-log-run.sh (no line), tex_cube_rd (the
road refuses it; the SPIR-V road reads 0), r_amp_off and r_nofrag (the SPIR-V road taken where the road must take it).
`r_oob2` compared a lane it does not check with itself as a difference: memory past a buffer's length that reads as a
NaN made it fail now and then on both roads (seen once in this round's runs); that lane now takes what was read, bit for
bit.

- `sweep.py --reflect` over the AIR cache (`w16/sweeps.sh`: round 5's list, the round's last NVK and translator,
  `AIRSWEEP_GL=1`; airsweep asks as the plugin does with a version-12 NVK): of 10,814 functions the frontend translates
  5,929 (5,927 at 3.0.32; the cube copy kernel among the new ones), every reflection equal to the translator's (different
  0, not reflected 0), the same two MPS modules timing out in the translator's reflection. The refusals that are not a
  missing function-constant value: implicit imageblocks 26, instance acceleration structures 13, explicit imageblocks
  7, visible function tables 4, the rgb unpack 2, 64-component vectors 2, a visible-function reference 1 (55; 58 at
  3.0.32). Kept buffers: 446 functions asked about, 4 decided by the frontend (the same as the translator), 408 translate
  after the retry; no buffer the translator keeps is left unasked. WindowServer's functions on disk: 179 of 211 equal
  (32 refused: implicit imageblocks 13, explicit 3, the rest constants not given); their constant variants 26 of 26;
  CoreAnimation's and RenderBox's recorded sets 193 of 193; the desktop's recorded sets (`w16/desk/records.py`: the
  `.fcwarm.v1` and `.nirwarm.v1` records of every readable cache, 451) 451 of 451, 49 asked about, none left unasked
  (2 on 3.0.32).
- On the card (`w16/cp2-runs.sh`: the development plugin, this tree's NVK and this round's translator through
  `PLUGIN_RUN_INSTALLED=w16/inst`, `MESA_SHADER_CACHE_DISABLE=true`; the four fault counters 0 before and after every
  run; WindowServer logged no GPU error):
  - With `NVMTL_AIR_NIR=1`, 156 tests pass twice and once with the first run's caches. With `NVMTL_AIR_NIR=0`, 155
    pass the same three ways.
  - `PLUGIN_RUN_CORRUPT=1`: every test that dispatches or draws fails on both roads, and the four refusals pass.
  - Compute with `NVMTL_COMPUTE_ROBUST=1`: 90 pass on each road.
  - `PLUGIN_RUN_NO_SPIRV=1`: 23 of the road's tests make SPIR-V (the 21 kept-buffer retries, r_fckept_a and b), and
    every other passes.
  - The dumped attachments are equal on both roads byte for byte: 37 render (with r_nofrag's depth) and 5 tile.
  - The four new tests pass on both roads, and fail on both with corrupted outputs.
  - The `ws_marker` trio, `warm-run.sh` on each road, `kept-warm-run.sh`, `spirv-log-run.sh` and `crash-run.sh` pass.
  - The pixel-coordinate tests without the hardware filter pass 9 of 9, framebuffer fetch off and by copies 4 of 4, and
    the argument-buffer tests run 50 times each pass 150 of 150, on each road.
  - `airrun` (NVK directly): 7 pass, 59 refused, 0 fail.
- The translator's tests (`w16/ttests.sh`, `--no-fail-fast`): 2,600 pass and 26 fail, exactly the 26 that rounds 11 and 12
  fail. Host: `test_air_nir_plugin.py` (63 ok), `test_switch_registry.py` and `test_refusal_reasons.py` pass.
- What still uses SPIR-V on the main path: the kept-buffer retry (the translator's module of each function that indexes
  a buffer with data, at its first pipeline: 446 cache functions, 23 of the road's tests with `PLUGIN_RUN_NO_SPIRV=1`);
  the functions the road refuses (above: imageblocks, acceleration structures, visible function tables, among them
  WindowServer's variable blur); real multiview (`NVMTL_VERTEX_AMPLIFICATION=1`), programmable sample positions,
  framebuffer fetch by copies, mesh and object stages. What still uses the translator at all: those, the reflection of a
  function the road does not reflect, the SPIR-V warm-up of functions the road refuses, and the AIR-to-AIR steps whose
  output the road takes (the visible-function link, the tile rewrite, the mesh lowering).

## The translator's ignored globals and static-initializer order, texture handles stored into local objects, the kept-buffer facts (round 15)

Packages: 3.0.35 (checkpoint) and 3.0.36 (the round). NVK's AIR-to-NIR ABI is unchanged (version 12); the translator is
unchanged.

Part A (3.0.34 on the desktop since its boot at 03:34:34Z on 2026-11-29, read only): the installed plugin, NVK, both
translator copies and the five kexts are the package's (by UUID; NVAccel the macOS 26 variant), signed with leaf
42d3da3a...; the four counters 0 before and after; no Xid, channel recovery, device loss or "AIR to NIR off in" line,
no WindowServer GPU line, no crash or hang report; WindowServer's marker set at 03:34:47Z and cleared 60 s later. The
only SPIR-V pipelines were SecurityAgent's (16 or more of 112 or more): `custom_effect_fragment` ("made with the
translator at newFunctionWithName: the text IR does not parse: the text defines the global @llvm.global_ctors twice,
differently") and `custom_effect_vertex` beside it. Everything else took the road; the kept-buffer retry made 83 first
requests (WindowServer 1 function, iconservicesagent 8, NotificationCenter 4, Spotlight 6, SecurityAgent 3); no SPIR-V
warm-up of a function the road takes.

**The globals the translator never reads, and its order of static initializers (item 1).** SecurityAgent's
`custom_effect_fragment` is RenderBox's custom effect with an effect function linked into it at pipeline creation. The
translator's linker appends the linked module after the entry's (`linked_functions.rs append_dependency_module`) and
keeps a global defined again with another line, so the linked text gives `@llvm.global_ctors` twice: the custom
effect's lists its two static initializers, the effects linked into it list none (`[0 x ...] zeroinitializer`). The
frontend refused the text. The translator never reads that line: its text sanitizing (`tools.rs
sanitize_ll_text_with_datalayout`) and its reader (`native/ir is_ignored_global`) leave out every line that begins,
after its leading white space, with `@llvm.global_ctors`, `@llvm.global_dtors`, `@llvm.used` or `@llvm.compiler.used`,
and it runs every function of the section `air.static_init` at the entry in the order the text defines them
(`native/parse.rs` marks a function by the section its define line names; `inject_static_initializer_calls` calls them
in the module's order, and the suffix `inline_simple_static_initializers` moves into the entry keeps that order). The
frontend now does both (`air_translator_ignored_global` in `air_dedupe_globals`; `air_fc_specialize` runs the section's
functions in define order). Before, it ran `@llvm.global_ctors`' order first; RenderBox's modules list
`shader_blend`'s initializer before the custom effect's, which the text defines first; the two write disjoint globals.
A linked function's SPIR-V line now says "made with the translator at the link".

**A texture handle stored into a local object (item 1, the effects themselves).** With the text parsed, two of
RenderBox's three effects (`displacementMap_v1`, `distanceGradient_v1`, linked by the translator's own link offline,
`w18/b1/link`) were refused next: they store their texture arguments into a local `RB::Layer` beside an array a loop
fills, and sample the arguments themselves; once the effect is inlined the store stays, because the array's run-time
index keeps the object in memory. The translator stores a pointer into a local pointer field as an `OpConstantNull` of a
64-bit integer and keeps the object aside for a load of that field (`native/emitter/body/reinterpret_pointer.rs
emit_pointer_to_local_field_store`). The frontend now stores a texture or sampler handle into a field of a local object
at a place known when the shader is made (an alloca, through GEPs of constant indices) the same way, as eight zero
bytes. A load of such a field as a handle stays refused (the translator forwards the object it kept aside). Offline,
`custom_effect_fragment` linked with each of the three effects: 7 reflections equal to the translator's, 0 different, 2
refused for a texture a made-up constant set leaves out (SecurityAgent's own effect and constants are in caches that
belong to `_securityagent`).

**The kept-buffer decision: its facts, read from the translator's own modules (item 2, step 1 of the plan).** Not
ported. `airsweep` `AIRSWEEP_SPV_DIR=<dir>` writes the translator's module of every function it asks for kept buffers,
as the plugin gets it before the lowering, and `tools/air-nir/kept_facts.py` walks those modules as
`buffer_addresses.rs kept_roots` does, line for line, by the SPIR-V grammar (rspirv's operands). Over the 446 functions
of the AIR cache that ask, its kept sets equal the lowered modules' for all 444 the translator makes: 0 different. What
decided each of the 677 asked buffers:

| in the translator's module | buffers |
|---|---|
| not kept: no access-chain index reaches data (OpPhi values followed, Input loads, arithmetic) | 433 |
| kept: an index reaches an OpLoad of a StorageBuffer pointer | 135 |
| kept: an index reaches an OpLoad of a Function variable | 30 |
| not kept: the block holds no runtime array (a reference argument made a sized array of words) | 54 |
| no StorageBuffer variable at that binding | 25 |

None was decided by the 96-id budget, an image read, a call or a bad use. By function: SceneKit's post-tessellation
vertex functions (222) keep buffer 14 where its index is a StorageBuffer load (95) and never buffers 7 and 15, whose
indices are the patch id and the loop counters of the control-point loops (OpPhi with OpLoopMerge in the translator's
module); Apple's GL `__main` (113) keeps buffer 0 in 30, through one of its 377 to 2,190 Function variables. The
frontend asks about every phi and every load (`air_pre_data`), so what decides each class is how the native emitter
makes the SPIR-V: which phis it emits as OpPhi and which it turns into Function variables (its CFG construction:
`native/rewrites.rs`, `owned_cfg.rs`, `reloop_nest/`, `relooper.rs`, the emitter's phi claims), which locals stay
Function variables (`native/ir/alloca.rs`, the inliner), and how it types each buffer (`native/ir/raw_buffer.rs`,
`pointer_pointees.rs`, `metadata_pointees.rs`, the emitter's parameter pointees, the passes that make the
descriptor's block). Each is thousands of lines whose outcome is a property of the emitted SPIR-V; a rule on the AIR
that only gives the same answers would be the road's own, which the owner ruled out. The retry stays as in 3.0.32
(`w18/b2/classes.md`: the classes, counts and the parts each needs).

**Left.** The port of those parts of the native emitter, class by class with the facts above as the check; explicit
imageblocks (item 3 waited on item 2, as asked); the rest as round 14 left it.

### Tested (round 15)

| test | what | tolerance |
|---|---|---|
| r_linkctor | a fragment whose module runs a static initializer (program-scope constants from function constant 0) calling a visible function linked at pipeline creation whose module runs its own: the linked text gives `@llvm.global_ctors` twice, differently, and both initializers run | 1e-5, both roads the same bytes |
| r_texlocal | a texture stored into a local structure beside an array a loop fills, the structure handed by reference to a helper that reads only the array; the texture sampled through its argument (built at -O1 with the member stored as RenderBox's AIR stores it, a pointer store: this Metal compiler copies a texture member as an integer) | 1e-6, both roads the same bytes |

Each fails with the NVK before its change (`w18/nvk-3034base.dylib`, 3.0.34's frontend; `w18/nvk-b1.dylib`, after the
first change): the SPIR-V road taken where the road must take it, with SecurityAgent's reasons ("the text defines the
global @llvm.global_ctors twice, differently", "a texture handle used as a value"). Both pass with
`PLUGIN_RUN_NO_SPIRV=1` and fail on both roads with `PLUGIN_RUN_CORRUPT=1`.

- `sweep.py --reflect` over the AIR cache (`w18/sweeps.sh`: round 5's list, the round's last NVK, round 14's translator,
  `AIRSWEEP_GL=1`): of 10,814 functions the frontend translates 5,929, every reflection equal to the translator's
  (different 0), the same two MPS modules timing out in the translator's reflection. The refusals that are not a missing
  function-constant value: 55, as at 3.0.34 (implicit imageblocks 26, instance acceleration structures 13, explicit
  imageblocks 7, visible function tables 4, the rgb unpack 2, 64-component vectors 2, a visible-function reference 1).
  Kept buffers: 446 functions asked about, 4 decided by the frontend (the same as the translator), 408 translate after
  the retry, 284 of them the translator keeping none; the exact port decides none more. WindowServer's functions on disk:
  179 of 211 equal; their constant variants 26 of 26; CoreAnimation's and RenderBox's recorded sets 193 of 193; the
  desktop's recorded sets (453, `w16/desk/records.py` this round) 453 of 453, 49 asked about.
- On the card (`w18/cp1-runs.sh`, the checkpoint in `w18/cp1` and again at the final code in `w18/cp2`: the development
  plugin, this tree's NVK and round 14's translator through `PLUGIN_RUN_INSTALLED=w16/inst`,
  `MESA_SHADER_CACHE_DISABLE=true`; the four fault counters 0 before and after every run; WindowServer logged no GPU
  error):
  - With `NVMTL_AIR_NIR=1`, 158 tests pass twice and once with the first run's caches. With `NVMTL_AIR_NIR=0`, 157
    pass the same three ways.
  - `PLUGIN_RUN_CORRUPT=1`: every test that dispatches or draws fails on both roads, and the four refusals pass.
  - Compute with `NVMTL_COMPUTE_ROBUST=1`: 90 pass on each road.
  - `PLUGIN_RUN_NO_SPIRV=1`: the same 23 of the road's tests as round 14 make SPIR-V (the kept-buffer retries), and
    every other passes.
  - The dumped attachments are equal on both roads byte for byte: 40 render and 5 tile.
  - The two new tests pass on both roads, and fail on both with corrupted outputs.
  - The `ws_marker` trio, `warm-run.sh` on each road, `kept-warm-run.sh`, `spirv-log-run.sh` and `crash-run.sh` pass.
  - The pixel-coordinate tests without the hardware filter pass 9 of 9, framebuffer fetch off and by copies 4 of 4, and
    the argument-buffer tests run 50 times each pass 150 of 150, on each road.
  - `airrun` (NVK directly): 7 pass, 59 refused, 0 fail.
- The translator did not change. Host: `test_air_nir_plugin.py` (67 ok: it failed at 5a5ddf5b, its list of the render
  road's refusals older than round 14's no-fragment change; two checks added for this round's rules, each failing
  without what it guards), `test_switch_registry.py` and `test_refusal_reasons.py` pass.
- What still uses SPIR-V on the main path: the kept-buffer retry (the translator's module of each function that indexes
  a buffer with data, at its first pipeline: 442 of the 446 asking cache functions, 23 of the road's tests with
  `PLUGIN_RUN_NO_SPIRV=1`; on the desktop at 3.0.34's boot, WindowServer's `fixed_frag_lpf_cpf` and RenderBox's
  path, stroke, mask and gradient stages in iconservicesagent, NotificationCenter, Spotlight and SecurityAgent); the
  functions the road refuses (above: imageblocks, acceleration structures, visible function tables, among them
  WindowServer's variable blur); real multiview, programmable sample positions, framebuffer fetch by copies, mesh and
  object stages. What still uses the translator at all: those, the reflection of a function the road does not reflect,
  the SPIR-V warm-up of functions the road refuses, and the AIR-to-AIR steps whose output the road takes (the
  visible-function link, the tile rewrite, the mesh lowering).

## The translator's kept-buffer decision ported, parts 1 to 4 (round 16)

Packages: 3.0.37 (checkpoint, part 1) and 3.0.38 (the round). NVK's AIR-to-NIR ABI is unchanged (version 12); the
plugin and the translator are unchanged.

Part A (3.0.34 on the desktop since 03:45Z on 2026-11-29, read only): the four counters 0; no crash or hang report; no
WindowServer GPU line; the fault log holds only round 15's own SPIR-V-road test lines and AppKit's layout noise.

**What the port is.** The translator's wrapper keeps a buffer a storage-buffer descriptor when an access chain rooted at
its StorageBuffer variable has an index `data_dependent` calls data (`wrapper/src/buffer_addresses.rs`: an `OpLoad` of
anything but an Input variable, an image op, an atomic load, an `OpFunctionCall`, or more than 96 distinct ids reached
through the index's operands, `OpPhi` values followed), the root's block holds a runtime array and its pointers have no
other use. Round 15 found which of these decided each of the 677 buffers the AIR cache's functions ask about
(`kept_facts.py`, 444/444). Every class turned out to depend on the CFG construction first: a function the translator's
structured plan admits keeps its phis `OpPhi` and every value SSA; a function it constructs (`construct_cfg_functions_module`:
relooper, reloop_nest) spills its phis and the values its restructured blocks share into Function variables, whose
loads are data. So the parts follow what an index becomes (`w20/port-order.md` in the work folder):

- **Part 1** (`air_k16_part1`, `air_k16_index`, `air_k16_chain`): the index as the emitter makes it, in a module the
  translator leaves in one block (a one-block function is never constructed). The values an index may be built of, with
  what the translator makes of each: constants; `[[vertex_id]]`, `[[instance_id]]`, a fragment's `[[position]]` and its
  inputs (an `OpLoad` of an Input variable and its conversion, `passes/stage_input`, `collapse.rs` `LoadVar`*); a helper's
  parameter (the caller's argument once `inline_all_emitted_helpers` splices it, an `OpFunctionParameter` otherwise, the
  buffer then a bad use: not kept either way); integer and float arithmetic, conversions, constant-lane extracts, freeze,
  and the AIR calls lowered to one GLSL `OpExtInst` or an `OpConvert*` (with `finalize.rs`'s NaN select). Every value is
  bounded in the ids it adds, and a chain whose bound passes 96 is not decided. A buffer whose every access chain has such
  indices, and whose pointers are only GEP bases, casts, load addresses or helper arguments, is not kept.
- **Part 2** (`air_k16_cfg`): the structured plan, traced through `structured_plan` (plan.rs), `structured_plan_inner8`
  (straddle.rs), `forest_loop_merges` (loop_merges.rs) and the checks of reject.rs, for a CFG of self loops and nested
  single-entry single-exit selections: the plan is admitted on its first attempt, every phi stays an `OpPhi`
  (`emit_phi_resolved`), nothing is selected for construction, and no later tier makes the module (`needs_raw_construction`
  is false; the raw tier would keep the plan). Helpers stay one block, no buffer's pointer goes to one (a refused byte cursor
  is spliced and emitted again with the relooper feed), and textures and samplers are only sampled or read.
- **Part 3**: do-while loops of more than one block (a header entered from one block, one latch that is the loop's only
  exit, into a block it alone reaches), the self loops in them exiting into the latch through `MergeIsEnclosingContinue`
  (`split_no_phi_overlap`, `synth_dowhile_continue`), the latch the loop's break-or-continue block
  (`loop_break_continue_merge`); a post-tessellation vertex function's `[[patch_id]]` and `[[position_in_patch]]`
  (PrimitiveId, TessCoord); memset and memcpy of a constant length between locals.
- **Part 4**: loops inside loops, a header ending in a selection (`split_loop_header_selection`), selections inside loop
  bodies, and merges several selections share when each lies in the region of the next (`unique_selection_merges`: each
  collides, `synth_unique_selection_merge` or its `_phi` form gives it its own merge block, the shared merge's phis carried
  through new `OpPhi`).

A function is decided only when every buffer it asks about is: by a part, or by round 12's rule for a buffer surely
kept. Anything else keeps the retry, and with `NVMTL_AIR_NIR_DEBUG=1` the frontend prints why
(`tools/air-nir/kept_port_reasons.py` counts them over a sweep). A module with function constants and branches is left to
the retry: the translator specializes it first and prunes the branches that become literal (`fc_air_specialize.rs`,
`fold_static_init_struct_fields`), a CFG the port has not read.

**What it decides.** Of the AIR cache's 450 functions the decision concerns (446 asked at 3.0.36, round 12's rule decided
4), the road now decides 173 (169 of the 446), every one the same as the translator's lowered module and as
`kept_facts.py`'s verdicts, 0 different; the translator's own planner admitted every one of the 169 on its ordinary path
(`METAL2VULKAN_RETRY_DEBUG=1`: `planner: ... mode=ordinary result=admit`), as the port claims. SceneKit's
`commonprofile_vert` with two self loops and a three-block loop (63) and with nested loops, selections in loops and
shared merges (64), VFX's `bloom_blur` fragments (28), RenderBox's `path_cubic_vert` (8), CoreAnimation's
`buffer_image_blit_frag` (4), RenderBox's `mask_coverage_fragment` (2), and the 4 of round 12. 277 still ask, by what the
port has not reached: a switch (99: SceneKit's 37- and 47-block shapes, which also keep buffer 14, a kept decision the port
does not make yet), a helper with a branch (94: GL `__main` 73, RenderBox's path and stroke stages 18), an argument kind
(75: GL programs' 52, VFX particles, `edr_scale`), a buffer's use (3: byte buffers read at mixed widths), function
constants with branches (2), other CFG shapes (4). On the desktop's recorded constant sets (456, 50 asking) the road
decides none yet: RenderBox's gradient and mask fragments have arguments that exist only under a function constant and
branches on them (44), its path and stroke vertex stages helpers with branches (6).

**What is left, in rounds.** The kept decision itself (the block's type, `passes/stage_input` buffer binding over the
emitter's parameter pointees and `ir/raw_buffer.rs`; the forms), with switches (`lower_unstructured_switches`, switch
merges) and loops inside selections (`merge_collides_with_outer_selection_from`, `split_phi_overlap`): SceneKit's 95, one
round. Function constants (the specialization's folding of the CFG) and helpers with branches (`inline_multiblock`), then
pointer phis and selects (`pointers/phi_merge.rs`, `raw_select.rs`: RenderBox's path stages, the desktop's largest retry
group) and its gradients: two rounds. GL's locals (`ir/alloca.rs`, `local_field_forward.rs`): one round.

### Tested (round 16)

| test | what | tolerance |
|---|---|---|
| r_k16 | a vertex helper (noinline) reading a device buffer at an index of `[[vertex_id]]` and `[[instance_id]]`, a fragment's byte read at an index of `[[position]]` through floor, min and a conversion | 1e-6 |
| r_k16b | a constant block read at a self loop's counter, a device byte buffer read inside an if at an index of `[[position]]` | 1e-5 |
| r_k16c | a constant buffer read in a do-while loop's inner self loop at an index of both counters (SceneKit's loop shape) | 1e-6, exact sums |
| r_k16d | a constant buffer read in an inner loop whose header is a selection, two selections merging at its latch, after three nested ifs merging at one block (SceneKit's 17-block shape) | 1e-6, exact sums |

With `PLUGIN_RUN_NO_SPIRV=1` each makes no SPIR-V (the road decided its kept set), and so do `r_rleblit`, `r_qcblit`,
`r_rleblit8`, `r_qcblit8`, `r_qcblit8m`, `r_rleblit_nan`, `r_rleblit_helpers`, `r_qcblit_helpers`, `r_fckept_a` and
`r_fckept_b`; on the NVK before each part (`w20/nvk-3036base.dylib`, then the part before) each makes SPIR-V. Each
fixture's decision is the translator's (airsweep `KSELF` on its AIR). They pass on both roads with the same bytes and fail
on both with `PLUGIN_RUN_CORRUPT=1`.

- `sweep.py --reflect` over the AIR cache (`w20/sweeps.sh`): reflections 5,929 equal, 0 different, the same refusals as
  round 15 and the same two MPS crashes. Kept buffers: 277 functions ask (446 at 3.0.36), 173 decided by the road (4 at 3.0.36), all
  the same as the translator; the translator's planner admitted each of the port's 169 on its ordinary path. WindowServer's functions on disk 179 of 211 equal (7 ask, 6 decided); their constant variants
  26 of 26; CoreAnimation's and RenderBox's recorded sets 193 of 193 (33 ask); the desktop's recorded sets 456 of 456 (50
  ask). `kept_port_check.py` checks every decision against the lowered module and `kept_facts.py`'s verdicts.
- `tools/air-nir/kept-port-stress` (38 fragments of loops, ifs, nests, breaks, continues, switches and indices of
  counters, positions and loaded values, compiled and swept, nothing on the GPU): 20 decided, all the same as the
  translator; the 18 others ask.
- On the card (`w20/cp2-runs.sh`, the checkpoint in `w20/cp1` and the final code in `w20/cp2`; the development plugin,
  this tree's NVK, round 14's translator, `MESA_SHADER_CACHE_DISABLE=true`; the four fault counters 0 before and after
  every run; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 162 tests pass twice and with the first run's
  caches, with `NVMTL_AIR_NIR=0` 161; `PLUGIN_RUN_CORRUPT=1` fails every test that draws or dispatches on both roads;
  compute with buffer robustness 90 of 90 on each road; `PLUGIN_RUN_NO_SPIRV=1` 149 pass and 13 make SPIR-V (23 in
  round 15: the kept-buffer retries the port does not decide yet); the dumped attachments 51 render and 5 tile the same
  bytes on both roads; the `ws_marker` trio, the warm-up, kept warm-up, SPIR-V log and crash scripts pass; `airrun` 7
  pass, 59 refused, 0 fail; pixel-coordinate, framebuffer-fetch and 50-times argument-buffer tests as round 15.
- Host: `test_air_nir_plugin.py` (67 ok), `test_refusal_reasons.py` and `test_switch_registry.py` pass. The translator
  did not change.

## The kept-buffer port, parts 5 to 8: switches, splits, constant buffers kept, helpers with branches, guarded loops, shared arms (round 17)

Packages: 3.0.39 (checkpoint, part 5) and 3.0.40 (the round). NVK's AIR-to-NIR ABI is unchanged (version 12); the
plugin and the translator are unchanged.

Part A (3.0.34 on the desktop since the boot at 03:34Z on 2026-11-29, read only): the four counters 0; no Xid, channel
recovery or device loss; no crash or hang report; no WindowServer GPU line; every "AIR to NIR off" line is round 16's
own `plugin_run`. The SPIR-V road's records: 41 kept-buffer retries (RenderBox's path, stroke, gradient, mask, alpha and
custom effect stages, CoreAnimation's `fixed_frag_lpf_cpf` in Finder and WindowServer, RustDesk's `fragmentMain`), 4
`custom_effect_fragment` links with `@llvm.global_ctors` twice (fixed in 3.0.35) and their vertex partners, and two
mediaanalysisd softmax kernels the frontend refuses (an argument's index computed from a function constant, the request
giving none: a binding question, not the CFG folding below, left for a later round).

**Part 5: the CFG the planner reads** (`air_k16_graph`). The port's model of a function's CFG is now the translator's
after the transforms that run before planning, as a graph of the source blocks in layout order, named as the text names
them (the label's number), successors in the translator's order:

- *Switches* (`emitter/functions.rs` `emit_function`, `native/cfg/blocks.rs`): when any switch's default is its
  inferred merge (`switch_default_is_inferred_merge`; `infer_switch_merges`: the first block after the switch in layout
  that every target reaches on every path, `all_paths_reach_target` with its memo), every switch goes through
  `lower_switches`: one whose merge is missing, is its default, or whose case order requires it
  (`switch_case_order_requires_ladder`, `first_reachable_case_targets`) becomes a ladder (the switch block tests the
  first case, one block per further case, a middle one's false edge through a pass-through, the last one's to the
  default); the others stay `OpSwitch` selections. A bypass merge `normalize_switch_bypass_merges` would rewrite is not
  ported; a switch inside a loop is not ported.
- *Splits* (`forest_loop_merges`, loops by body size and header name): a loop whose one exit is a latch
  (`MergeIsEnclosingContinue`) or the merge of a selection whose header is outside its body
  (`merge_collides_with_outer_selection_from`) gets a pass-through block in front of the exit, carrying the exit's phis'
  incoming values in new phis when it has phis (`split_phi_overlap`; `split_no_phi_overlap` otherwise). A loop exiting
  into a latch whose loop the planner takes first is not ported (its latch is then the synthesized continue).
- A loop inside a selection is ported when its exit (the split) lies in the selection's region:
  `selection:straddle-loop-merge` does not fire. A phi's value is counted, in the 96-id budget, with the phis the
  splits and synthesized merges may put in front of its block (one per selection whose post-dominator it is, one per
  split).

*Constant buffers kept* (`air_k16_part1`'s constant buffers). An unsized constant buffer without `air.struct_type_info`,
read only through GEPs of one 32-bit scalar type, indexed with a value loaded through a buffer, is a block of a runtime
array in the translator's module (`passes/stage_input` buffer binding: a pointee of no structure without a layout is
`struct { elem[] }`, a raw one `struct { uint[] }`; `ir/metadata_pointees.rs` gives a structure only with a layout or a
pointer phi), its index data, its pointers only GEPs and loads: kept, decided when the function's CFG is in the ported
class, read as round 12's kept buffers (32-bit words, no guarded store). SceneKit's 37- and 47-block post-tessellation
vertex functions (95: buffer 14 kept, 7 and 15 not) are decided.

**Part 6: helpers with branches.** `emit_function` plans every function as it plans the entry and
`inline_all_emitted_helpers` splices a helper with branches at its call (`inline_multiblock`: the block split at the call,
the returns a branch to the continuation with an `OpPhi` of the returned values). A helper's CFG is read with the entry's
class, and its splice is ported where it is plain: the call in a block of the entry or of another such helper, that
ends in a branch to one block or a return and is no loop header (no merge instruction to lift past the call). The text
inliners that would merge a helper into the entry before planning do not run on the modules the port covers.

**Part 7: loops entered from a conditional branch** (a guard: Apple's compiler branches from it to the loop's header
or to its exit): the guard is a selection whose arm holds the loop, the exit split in front of its merge as part 5 ports;
the regional dispatch `requires_loop_exit_sibling_dispatch` would choose instead is ported as a check (not decided).

**Part 8: selection arms two tests share** (`if (a && b) X else Y`; `air_k16_privatize`). `structured_plan` first
privatizes the deep shared continuations (`privatize_shared_continuations_for_ladder`,
`privatize_deep_shared_continuations`): a selection header that does not dominate its post-dominator, branching from a
block it dominates to one it does not (other than that post-dominator, and reaching it), has that block's dominated
region cloned for its side (`find_deep_shared_continuations`' order: headers deepest first, then block and successor
order; `privatize_dominated_region`'s limits; again until none, at most 64 rounds), and plans the result. The port clones
the same blocks in its graph (kept in the translator's block order: a ladder's blocks after their switch, clones at the
end) when the region holds no loop header or switch; an index through a phi of a block a clone branches into is not
ported (the clone's copy of the value adds ids the budget does not count). Switches of up to 16 cases are read.

**What it decides.** Of the AIR cache's 450 functions the decision concerns, the road decides 269 (265 of the 446 asked,
round 12's 4; 173 at 3.0.38), all the same as the translator's lowered module and `kept_facts.py`; the translator's
planner admitted every SceneKit function on its ordinary path. 181 still ask: arguments of kinds not ported (75: GL's
vertex inputs and front-facing 52, VFX particles' argument buffers 13, `edr_scale`'s colour inputs), GL `__main` (73:
its `#internal_main` has about 2,100 blocks, past the planner's local budget, so the translator does not plan its
source CFG, and its blocks are named), function constants with branches (16: RenderBox's path, stroke and mask stages, which parts 6 to 8
brought that far), merges shared across regions (3), a cursor argument (2), byte buffers read at mixed widths (4), and
8 others. The desktop's recorded sets: none of
the 50 asking records yet (RenderBox's gradients and masks: arguments gated by a constant and colour inputs, and the
constants' branches; path and stroke: a cursor argument, a shared arm, a pointer phi).

**Function constants, measured.** The translator prunes a constant's branch before planning even when no static
initializer's structure is folded: `r_k17d`'s shape (`if (constant) { loop }`) plans 8 blocks with the constant true
and 6 with it false. The pipeline is the specialization (`fc_air_specialize.rs`), `fold_static_init_struct_fields`,
then `static_init_foldable_global_values` and `fold_static_initializer_constants` (`native/ir/static_init.rs`: loads of
the initializer's globals, extracts, `icmp eq`/`ne` and against 0, selects, then `prune_constant_cfg_edges`), then
`prune_literal_branch_dead_blocks`. An attempt that read such a module's CFG as the AIR has it decided `r_k17d` the same
as the translator, but on a CFG that is not the translator's, so it was not kept; the module keeps the retry.

**What is left, in rounds.** Function constants (the pipeline above, then the gated arguments and colour inputs of
RenderBox's gradients and masks): two rounds. Cursor arguments (`emitter/body/calls.rs`' byte-cursor refusal over the raw
offsets): one round. Cloned regions with loops, merges shared across regions, `privatize_trivial_cross_arm`: one round.
Pointer phis and selects (`phi_merge.rs`, `raw_select.rs`): one round. GL needs the construction path (`reloop_nest`,
the relooper's spills), several rounds.

### Tested (round 17)

| test | what | tolerance |
|---|---|---|
| r_k17 | SceneKit's 37-block shape: a kept switch, a switch lowered to a ladder whose cases hold self loops (one exiting into another), a self loop in an if exiting into its merge's phi; an index buffer read at a counter plus a switch's stride (not kept), a constant float buffer at twice the index read (kept, read past its end: 0) | 1e-6, exact sums |
| r_k17b | a helper with branches and a loop (not inlined by Apple's compiler) called from the entry's last block, the entry reading a constant buffer at a self loop's counter | 1e-5 |
| r_k17c | loops of a run-time count entered from their guards' branches, in the entry (reading a constant buffer at its counter) and in a helper with branches | 1e-6, exact sums |
| r_k17e | `if (a && b) X else Y`, Y shared by both tests (the second reads a device buffer at the pixel's row), X reading a constant buffer at a self loop's counter | 1e-5 |

With `PLUGIN_RUN_NO_SPIRV=1` each makes no SPIR-V (the road decided its kept set); on the NVK before its part (3.0.38's,
then 3.0.39's, part 6's, part 7's) each makes SPIR-V. Each fixture's decision is the translator's (airsweep `KSELF` on its
AIR). They pass on both roads with the same bytes and fail on both with `PLUGIN_RUN_CORRUPT=1`. `r_k17d` (in the work
folder, `w22/k17d`) is the function-constant measurement above, not a test of the road: it keeps the retry.

- `sweep.py --reflect` over the AIR cache (`w22/sweeps.sh`): reflections 5,929 equal, 0 different, the same refusals as
  round 16 and its two MPS timeouts. Kept buffers: 181 functions ask, 269 decided by the road, all the same as the
  translator (`kept_port_check.py` against the lowered module and `kept_facts.py`). WindowServer's functions on disk 179
  of 211 equal (7 ask, 6 decided); their constant variants 26 of 26 (3 ask); CoreAnimation's and RenderBox's recorded
  sets 193 of 193 (33 ask); the desktop's recorded sets 456 of 456 (50 ask, none decided yet). At the checkpoint one MPS
  kernel timed out while a build ran beside the sweep (28 s alone, refused as before).
- `tools/air-nir/kept-port-stress` (50 fragments, compiled and swept, nothing on the GPU): 37 decided, all the same as
  the translator; the 13 others ask.
- On the card (`w22/cp-runs.sh`: the checkpoint in `w22/cp1`, part 7's code in `w22/cp2`, the final code in `w22/cp2b`;
  the development plugin, this tree's NVK, round 14's translator, `MESA_SHADER_CACHE_DISABLE=true`; the four fault
  counters 0 before and after every run; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 166 tests pass twice
  and with the first run's caches, with `NVMTL_AIR_NIR=0` 165; `PLUGIN_RUN_CORRUPT=1` fails every test that draws or
  dispatches on both roads; compute with buffer robustness 90 of 90 on each road; `PLUGIN_RUN_NO_SPIRV=1` 153 pass and
  13 make SPIR-V (the retries the port does not decide yet); the dumped attachments 55 render and 3 tile the same bytes on
  both roads; the `ws_marker` trio, the warm-up, kept warm-up, SPIR-V log and crash scripts pass; `airrun` 7 pass, 59
  refused, 0 fail; pixel-coordinate, framebuffer-fetch and 50-times argument-buffer tests as round 16.
- Host: `test_air_nir_plugin.py` (67 ok), `test_refusal_reasons.py` and `test_switch_registry.py` pass. The translator
  did not change.


## The kept-buffer port with function constants folded, buffers passed to helpers (round 18)

Packages: 3.0.41 (checkpoint, part 1) and 3.0.42 (the round). NVK's AIR-to-NIR ABI is unchanged (version 12); the
plugin and the translator are unchanged.

Part A (3.0.40 on the desktop since the boot at 16:46Z on 2026-11-29, read only): the four counters 0; no Xid, channel
recovery or device loss, no "AIR to NIR off", no crash or hang report, no WindowServer GPU line; WindowServer's marker
cleared after 60 s. The SPIR-V road's 30 records in 6 processes are all kept-buffer retries (RenderBox's path, stroke,
gradient, mask, alpha and custom effect stages, CoreAnimation's `fixed_frag_lpf_cpf`); `custom_effect_fragment`'s
`@llvm.global_ctors` reason of 3.0.34 is gone.

**Part 1: function constants, folded as the translator folds them** (`air_k18_build`). Round 17 left every module with
function constants and branches to the retry. Before it plans a function the translator folds what its constants
decide, and the port now reads the module as that leaves it:

- the specialized text (`fc_air_specialize.rs`, round 13's `air_tx_run`) and `fold_static_init_struct_fields`, which
  leaves the text as it is when `candidate_structs` finds no structure (a module with one, or with
  `air.is_function_constant_defined`, keeps the retry: CoreAnimation's `fixed_frag` uber-shaders);
- `static_init_foldable_global_values` (`meta/globals.rs`, `air_k18_foldable`, line for line): the static initializers'
  values of the globals derived from an `air.fc_initializer` global through the initializers' stores and locals, read
  nowhere in the shader's functions but by a load, the initializer globals themselves left out. Without the request's
  constants the initializer globals read 0 (`integer_initializer` of an undef one), so a module swept without them is
  folded too;
- `Emitter::new`'s `fold_static_initializer_constants` (`native/ir/static_init.rs`, `air_k18_fold_fn`): every function
  in the module's order, its instructions in the text's order; a load of such a global, an `extractelement` of a folded
  vector at a constant lane, `icmp eq`/`ne` of two integers, `icmp ult`/`uge` against 0 and a `select` on a folded
  condition become substitutions, LLVM's literals read as its text prints them (`i1 true`/`false`, other integers
  signed: a folded load is the global's unsigned value, so an `i8` 255 is not `-1` here, as there). Where a function has
  any, `prune_constant_cfg_edges`: a branch on `true` or `false` and a switch on a literal (matched by the case's text)
  go to their one target, the blocks no longer reached are dropped and the phis lose the incomings of the edges gone;
  then `prune_unreachable_function_bodies` drops the functions no call of a kept block reaches from the entry and the
  static initializers. A substitution chain, a folded pointer, a vector literal an extract would fold, a load of a
  non-integer folded, `icmp samesign`, a select with fast-math flags (its condition does not parse there) are not
  ported; a branch the fold leaves on another literal (a load of an `i1` global: `1`) is not ported.
- The analyses read that view: the kept functions, blocks and instructions, a folded value as its literal (one
  OpConstant) or the value a folded select chose, the planner's graph without the dropped blocks (their labels and
  values keep their numbers).
- Arguments a constant gates (`specialize_function_constant_metadata`: the gate's value in
  `static_init_int_global_values`, which must agree with the frontend's own): enabled, the kind after the gate;
  disabled, a value is `ParamBinding::ZeroValue` (its constant zero) and a pointer `ZeroPointer`, ported where nothing
  the translator keeps uses it. Colour inputs (`[[color(n)]]`, an input-attachment read) are arguments an index of
  which is not ported.

The view's kept blocks match the translator's planner (`METAL2VULKAN_RETRY_DEBUG=1`, `tools/air-nir/kept_port_blocks.py`)
on every function compared where no switch is left: about 840 over the asked cache files, the desktop's records,
CoreAnimation's and WindowServer's constant sets and the stress fragments, 0 mismatches.

**CoreAnimation's configuration structures and `air.is_function_constant_defined`** (after 3.0.42's package, commits
8a3aa655 and 0bd1669a). `fold_static_init_struct_fields` is ported line for line (`air_k18_sfold`: `candidate_structs`,
`function_bodies`, `Layouts`' sizes and GEP offsets, `run_static_init` following the one initializer's branches,
switches and phis on the specialized constants, the safe set, and per function the loads whose address resolves to a
stored field through selects the initializer's scalars decide). The view reads each folded load as the text's literal
(`%n = or ty 0, literal`: an unsigned decimal, read as SignedInt; `i1` as true or false) before
`fold_static_initializer_constants`. `air_fc_specialize` records where each `air.is_function_constant_defined` call's
uses were before replacing them; the view reads a given constant's as the text's `icmp eq i32 0, 0` (substituted with
true once the fold passes it, its function then one the prune runs on) and another's as the call it stays (a value the
planner branches on). A select the fold folds to a pointer is followed where it chose a global, one of the entry's
arguments (the argument itself), or where every use is dropped or ends in a folded load. CoreAnimation's `fixed_frag`
variants now read as the translator folds them (44 configuration loads each); the WindowServer variant on the desktop
still keeps the retry (an argument gate its static initializer computes through a phi, which
`static_init_int_global_values` does not follow, so the translator keeps the gate; and the planner rejects the shader).
Tests `r_k18e` and `r_k18f`.

**Part 2: buffers passed to helpers.** A buffer's pointer passed to a helper with branches present was not ported
(`emitter/body/calls.rs` may refuse a byte cursor, splice the call and emit again with the relooper feed). A pointer
that is a function's parameter itself, the entry's buffer argument or a helper's parameter it was passed to, is never
one: the emitter marks a name unmodeled only as the result of an instruction, and `raw_device_call_arg_id` finds every
such call's offset the parameter's own. The call passes the descriptor's pointer and `inline_all_emitted_helpers`
splices the helper, so the helper's access chains are the buffer's: a helper's parameter that every call passes one
buffer's argument reads as that argument for round 12's rule (a buffer surely kept), the buffers surely not kept and
part 5's constant buffers, and `air_k16_chain` follows it to its call sites for part 1's.

**What it decides.** The AIR cache: 269 of the functions the decision concerns, all the same as the translator, as at
3.0.40; 177 still ask, four that asked are now refused without asking when swept without constants (RenderBox's
`mask_accumulate_fragment` and `stroke_lines_vertex` read values their constants decide, as before). The desktop's
recorded sets: `stroke_lines_vertex` (1 of the 50 asking records). What the others need: every gradient, mask, alpha
and image fragment calls `composite_color`, which the translator does not plan (173 blocks after its switch ladders).
It is emitted with inferred merges (`emit_function`'s fallback: `infer_branch_merges`, `infer_loop_merges`), spliced
into the entry, and folded away by `constfold::prune_constant_cfg` once its arguments are the entry's literals
(`mask_color_fragment`'s module ends with 13 blocks and no construction); `construct_cfg_functions_module` only
restructures a function left with an unowned header or back edge. The port needs constfold's evaluation over the
spliced helper (`forward_eval`, `collapse_constant_selects`, `fold_branches`), or the fallback's emission and the
ownership checks, to say no construction happens; the path stages carry
pointer phis and selects (`phi_merge.rs`, `raw_select.rs`) and are kept; CoreAnimation's `fixed_frag` needs the
structure fold and `air.is_function_constant_defined`.

**What is left, in rounds.** A function the translator constructs (the plan rejected in a helper or the entry): its
construction's SSA values and spills, two rounds. Pointer phis and selects, the kept decision through them: one round.
`fold_static_init_struct_fields` and `air.is_function_constant_defined`: one round. Copied regions with loops and
merges shared across regions: one round. GL needs the construction path too, several rounds.

### Tested (round 18)

| test | what | tolerance |
|---|---|---|
| r_k18, r_k18b | function constants with branches (`rk18_twice` true and false, `rk18_pick` 2 and 5): an index loaded from a constant's global (folded to its literal), a loop in the arm a constant decides (dropped when false), an argument the constant gates (unwrapped or disabled) | 1e-6, exact sums |
| r_k18c | a device buffer passed, as the entry's argument itself, to a helper with branches and a loop that reads it at its counter and a constant (not kept) | 1e-6, exact sums |
| r_k18d | a device buffer and an index buffer passed to a helper with branches that reads the first at indices loaded from the second (kept, the others not) | 1e-6, exact sums |
| r_k18e | a constant structure the static initializer fills from function constants, read through `select (dyn == 0), @config, %buffer` (CoreAnimation's FragmentShaderConfig): the structure fold | 1e-6, exact sums |
| r_k18f | `air.is_function_constant_defined` of a constant not given (a call the translator's text keeps) beside one given | 1e-6, exact sums |

With `PLUGIN_RUN_NO_SPIRV=1` each makes no SPIR-V (the road decided its kept set); on the NVK before its part (3.0.40's
for r_k18 and r_k18b, part 1's for r_k18c, part 2's first commit for r_k18d, 3.0.42's for r_k18e, the structure
fold's commit for r_k18f) each makes SPIR-V. Each fixture's decision
is the translator's (airsweep `KSELF`). They pass on both roads with the same bytes and fail on both with
`PLUGIN_RUN_CORRUPT=1`.

- `sweep.py --reflect` over the AIR cache (`w24/sweeps.sh`): reflections 5,929 equal, 0 different, the same refusals
  and the same two MPS timeouts as round 17. Kept buffers: 269 decided by the road, all the same as the translator
  (`kept_port_check.py` against the lowered module and `kept_facts.py`), 177 ask. WindowServer's functions on disk 179
  of 211 equal (6 decided, 7 ask); their constant variants 26 of 26 (3 ask); CoreAnimation's and RenderBox's recorded
  sets 193 of 193 (33 asking records); the desktop's recorded sets 456 of 456 (49 asking records, 1 decided).
- `tools/air-nir/kept-port-stress` (nothing on the GPU): `run.sh`'s 50 fragments, 37 decided, all the same as the
  translator; `run_fc.sh` (`gen_fc.py`: 25 fragments with function constants, each with 8 constant sets and none, the
  `air.is_function_constant_defined` ones 4 more), 52 decided, all the same, the view's blocks the planner's on every function compared. Three of them read a buffer with
  data under a condition the fold leaves (`(fi & 2) != 0`, an `and` of a folded load), which the translator's
  `constfold::prune_constant_cfg` resolves only after planning: round 12's own kept answer is the rule intersected with
  the accesses LLVM's passes keep on the specialized module (`post_sure`), so such a read is kept only where it
  survives, as there; `GEN=gen_call.py` (8 fragments passing
  buffers to helpers with branches), 5 decided, all the same.
- On the card (`w24/cp-runs.sh`: the checkpoint in `w24/cp1`, 3.0.42's code in `w24/cp2b`, the final code in `w24/cp3`;
  the development plugin, this tree's NVK, round 14's translator, `MESA_SHADER_CACHE_DISABLE=true`; the four fault
  counters 0 before and after every run; WindowServer logged no GPU error): with `NVMTL_AIR_NIR=1` 172 tests pass twice
  and with the first run's caches, with `NVMTL_AIR_NIR=0` 171; `PLUGIN_RUN_CORRUPT=1` fails every test that draws or
  dispatches on both roads; compute with buffer robustness 90 of 90 on each road; `PLUGIN_RUN_NO_SPIRV=1` 159 pass and
  13 make SPIR-V (the retries the port does not decide yet, as round 17's); the dumped attachments 61 render and 3 tile
  the same bytes on both roads; the
  `ws_marker` trio, the warm-up, kept warm-up, SPIR-V log and crash scripts pass; `airrun` 7 pass, 59 refused, 0 fail;
  pixel-coordinate, framebuffer-fetch and 50-times argument-buffer tests as round 17.
- Host: `test_air_nir_plugin.py` (67 ok), `test_refusal_reasons.py` and `test_switch_registry.py` pass. The translator
  did not change.

## Tile functions, fetch by copies, sample positions, multiview and functions made without constants on the road (round 19)

Package: 3.0.43. NVK's AIR-to-NIR ABI is version 13 (`NVMTL_AIR_NIR_FETCH_COPY`, `NVMTL_AIR_NIR_AMPLIFIED` and
`request.amplification_count`, the former `reserved7`); the plugin changes with it; the translator is unchanged.
The kept-buffer port stays where round 18 left it. Round 19 took what still went to the SPIR-V road whole, in the
brief's order.

**Tile functions (implicit imageblocks).** A tile function (a kernel whose imageblock is `layout_implicit`:
CoreAnimation's `tile_downsample_*`, `tile_simd_blur_*`, `tile_average_luma*`, 26 functions of the AIR cache, 13 in
WindowServer's set) went to the translator twice: at `newFunctionWithName:` (the frontend refused the imageblock) and
at its tile pipeline (`nvmtl_tile_rewrite`, then its SPIR-V made at once). Now neither:
- the frontend, asked for a reflection only (`NVMTL_AIR_NIR_REFLECT_ONLY`), binds nothing for an implicit imageblock,
  reads its loads as 0 and drops its stores, and says the result is no pipeline (`NVMTL_AIR_NIR_RES_NO_PIPELINE`):
  its reflection is the translator's of the function as written (28 of 28 equal; the translator's
  `imageblock_layouts` and `implicit_imageblock_attachments` keys are not read by the plugin). A pipeline request for
  such a kernel is refused as before;
- `plugin/nvmtl_tile_rewrite.h` is the translator's tile rewrite (`native/tile_imageblock.rs` and the wrapper's
  checks) in C: the same text byte for byte and the same error messages. `tools/test_tile_rewrite.c` compares the
  two over the cache's 26 tile functions, the two test functions, the translator's own test shapes and 18 variants
  of them (explicit layouts, computed attachments, pixel rates, 8 attachments, two types, integer and 3- or 5-lane
  accesses, CRLF, ...) at 7 tile sizes and 5 sample counts: 1,925 cases, 0 different;
- with the road on, `nvmtl_tile_compute_pipeline` rewrites with it and makes the kernel as `newFunctionWithName:`
  makes one (`nvmtl_air_nir_lazy`); its SPIR-V is made only when something needs it (`_tileText`:
  `nvmtl_tile_kernel_spirv`, the call the tile pipeline made before). The road off, or a kernel the frontend does
  not reflect: as before (the translator's rewrite).

**Explicit imageblocks** (7: CoreAnimation's variable blur, MPS's Lanczos, `dogConv`) were read, not ported. The
translator stages the cells in a workgroup array whose width and capacity its IR analysis infers
(`native/ir/mod.rs` `infer_imageblock_cell_scale`, `infer_imageblock_lane_scales`, over its own instructions;
capacity `min(1024 * scale^2, 16384 / cell bytes)`, index `y * width * scale + x`), and its slice write
(`float_imageblock.rs lower_imageblock_slice_write`) writes one texel per invocation, refused unless the region is
1x1 (`imageblock_slice_region_is_one_texel`). Offline, Lanczos and `variable_blur_copy_base_mip_compute` do not
translate without their constants; `dogConv`, `dogConvFused` and `variable_blur_downsample_compute(_agx2)` do.
Porting that exactly ports a one-texel slice write; a correct one is a translator change on both roads.

**mediaanalysisd's softmax.** As the plugin asks for a function made without constants (`NVMTL_AIR_NIR_FC_VALUES`
with none given), all 34 softmax functions were already equal at round 18's NVK; the sweep's own default (no
`FC_VALUES`) is what refused them. `AIRSWEEP_PLUGIN_FC=1` (airsweep) asks a path-and-entry line as the plugin does,
against the translator's reflection without constants.

**Functions made without constants, as the plugin makes them.** That sweep (4,742 functions of the cache, all of
them refused by the default sweep for want of constants) found 375 reflections different from the translator's.
- `meta::present_gated_buffer_role`: a kernel's or a vertex function's gated buffer whose gate's global the
  translator's static-initializer values hold not 0 is a buffer (MPS's `isWeightHalf = !isWeightFloat`). Ported for
  the requests that give no constant (`air_tx_gate_unspecialized`: the round-13 text evaluation with nothing
  requested); where the translator's value and the function's own differ the translator's reflection is asked for.
- An argument buffer's embedded samplers (and a sampled embedded texture past 127) take their bindings before the
  constexpr samplers are placed (`build_reflection`'s `append_embedded_resources`, then `add_static_samplers`), in the
  reflection and in the translation's slots (RealityKit's `particle_primitive_*_frag`).
- Left: 13 MPS reductions and pooling gradients whose buffer the translator reflects `Unused`
  (`refine_buffer_access_from_entry` finds no token of the parameter in its entry's text) and the frontend
  `ReadOnly`.

**MPS's single-pass scan.** `air.{load,store}.{device,system}_coherent.*` as the translator emits them
(`native/emitter/ops/air_calls.rs`): a plain load or store through the pointer.

**Framebuffer fetch by copies** (`NVMTL_FETCH_COPY=1`, WindowServer's `nvfetchcopy=1`). Such a fragment went to the
SPIR-V road, whose module `nvmtl_fetch_copy.h` rewrites. With `NVMTL_AIR_NIR_FETCH_COPY` the frontend reads a
`[[color(n)]]` input as that rewrite reads it: a sampled 2D image of the same component type at set 3, binding
192 + n, fetched at `FragCoord.xy` converted to integers, level 0. The road's pipeline takes the copies' layout and
`fetch_copy` mask as the SPIR-V road's.

**Programmable sample positions.** `air.get_sample_position.v2f32` as `passes/air_calls/sample_positions.rs` lowers
it: the fragment's push range at 96, the index below 8 (0 past it), the same refusals; the reflection's
`fragment_sample_positions` is the translator's range.

**Real multiview** (`NVMTL_VERTEX_AMPLIFICATION=1`). With a version-13 NVK the road makes an amplified pipeline first
from both stages' AIR: `[[amplification_id]]` the view index (the translator's variant: a uint Input with BuiltIn
ViewIndex, flat in a fragment), `[[amplification_count]]` the count, a vertex function writing
`[[render_target_array_index]]` or `[[viewport_array_index]]` refused with `nvmtl_mv_vertex_refusal`'s words; the
plugin's SPIR-V variants (`nvmtl_amp_spirv_variants`) are made only if the road does not make it, and amplification
with tessellation stays refused. Found on the way, on both roads: in an amplified pipeline a fragment's add of a
constant to a value derived from the view index lost its fraction (NVK under multiview; `w26/runs/ampx-*`).

**Left, with what they would take.**
- Visible function tables (4 functions) need the visible-function link; the link itself (`linked_functions.rs`:
  `specialize_visible_function_tables`, `specialize_visible_function_references` with
  `native::inline_direct_function_pointer_consumers`, `specialize_opaque_triangle_intersection_tables`) is a
  text rewrite of several thousand lines; RenderBox's `custom_effect_fragment` takes the road through it today.
- 64-component vectors are `simdgroup_matrix_8x8` (MPS's `MatrixFullyConnected`, 2): `passes/air_calls/matrix.rs`,
  3,618 lines with its cooperative-matrix paths.
- The rgb565 unpack (2, the DXTn decompression kernels) and `color_conversion.MTL_VISIBLE_FN_REF` (1): the translator
  refuses them too, so neither road makes them.
- Mesh and object stages: `mesh_lower.rs` (2,023 lines, AIR to AIR) for 1 cache function.

### Tested (round 19)

| test | what | tolerance |
|---|---|---|
| r_tile, r_tile_ms_dispatch (with PLUGIN_RUN_NO_SPIRV=1) | the tile function's SPIR-V and its compute pipelines' kernels' are never made with the road on (fail with round 18's NVK or plugin) | as before |
| tools/test_tile_rewrite.c | the plugin's tile rewrite against the translator's, byte for byte | exact |
| r_fetch, r_fetch_mrt, r_fetch_noatt, r_rog | must take the road, by copies too | as before |
| r_spos | 4 programmable sample positions read by a literal, by a buffer's index and past the payload | exact |
| r_amp_mv | 2 views of a 2-layer target: the view index in both stages, the count 2 | exact |
| coherent | coherent(device) stores and loads, read back by the same thread | exact |
| fc_nogate | a kernel made without constants whose buffer a derived gate opens (its reflection: different with the version-13 NVK before, equal now) | exact |

On the card at 5dd4a8a4 (2026-11-29, `w26/cp-runs.sh`, `logs/r19-cp-runs.txt`; the four fault counters 0 before and
after every run; WindowServer logged no GPU line): every test on the road 175 (twice and warm) and on the SPIR-V road
174, `PLUGIN_RUN_CORRUPT=1` failing on both (the 4 refusal tests pass), compute with buffer robustness 92 of 92 on
both, `PLUGIN_RUN_NO_SPIRV=1` 162 with 13 descriptor retries (as round 18), 63 render dumps the same on both roads;
the tile tests (`NVMTL_TILE_SHADING=1`, the road under `PLUGIN_RUN_NO_SPIRV=1`), fetch by copies (5) and the
amplified set (`NVMTL_VERTEX_AMPLIFICATION=1`, 5) on both roads with their dumps the same; the WindowServer marker
trio, the warm-up, kept-buffer warm-up, SPIR-V-road log line and crash-marker scripts pass; the round's 11 new and
changed tests on both roads (failing under `PLUGIN_RUN_CORRUPT=1`); airrun 7 pass, 61 refused, 0 failed; nohw 9 of 9,
fetch off 4 of 4 on both roads, times 150 of 150 on both. Host tests: `test_air_nir_plugin.py` 76 ok (with the tile
rewrite's comparison over the cache), refusal reasons 5 arms, switch registry 68. Sweeps (`logs/r19/*-p6b.*`): the
cache 5,955 equal, 0 different, 4,857 refused (all but the 26 tile functions as round 18; kept buffers 269 decided,
0 different), 2 crashes as before; WindowServer 192 of 211 (179 before), its constant sets 26 of 26, CoreAnimation's
193 of 193, the desktop's 456 of 456; the plugin form 4,650 equal, 57 different (a buffer's access), 14 not reflected,
21 refused.

## Explicit imageblocks, run-time mip levels, visible functions, simdgroup matrices and mesh stages on the road (round 20)

Package: 3.0.44. NVK's AIR-to-NIR ABI stays version 13 (one request bit more); NVK's frontend, the plugin and the
translator change. The kept-buffer port stays where round 18 left it. Round 20 took what still went to the SPIR-V
road whole, in the brief's order.

**The translator's whole-slice extent.** Round 19 read the translator's slice write as one texel per invocation; it is
not: `passes/air_calls/imageblock_block_copy.rs` copies a block of more than one cell from the one invocation that
calls the write, one texel at a time. What was wrong is the extent of the whole imageblock (a slice whose size flag
is false or whose size is undef) in a kernel without `[[threads_per_threadgroup]]`: `static_imageblock_region` folded
the default local size (64x1x1) into a constant, so the copy wrote a strip of 64 cells into one texture row where
Metal writes the threadgroup's block. The translator's model of that extent is the threadgroup's
(`air.get_imageblock_width/height`: the local size's specialization constants), so the block copy now walks
`(local x * scale) * (local y * scale)` cells row by row (`rewrite_block_copy`), and the static region is folded only
when the dispatch fixes the local size. `ib_whole_nt`, `ib_widen`, `ib_layer` and `ib_uint` fail with round 14's
translator (`layer 0 texel (8,0) = 0000 3c00 0000 0000, expected 0000 0000 3c00 0000`) and pass with this one.

**Explicit imageblocks on the road** (`air_ib_*`). The translator's analysis (`native/ir/mod.rs`, `parse.rs`) runs over
the entry's instructions as the text has them, before the passes: whether the cells are shared (two coordinates, a
slice write), the APV extent, `[[threads_per_threadgroup]]`, `infer_imageblock_cell_scale` and
`infer_imageblock_lane_scales` (`TileCoordinates`: scale, lane scale, the strided term, the loop-counter bound, the
reach of a thread position, `constant_uniform_int`, `const_lanes_max`), the cell from `air.struct_type_info`. Shared
cells live in threadgroup memory, `min(1024 * scale^2, 16384 / cell bytes)` of them (the APV extent's `w * h`),
cell `(x, y)` at `y * width * scale + x`; otherwise a thread has its own two and every `air.imageblock_data` is the
first. A slice write is the block copy and the one-texel writer: the region gate (past the texture's size the
coordinate is all ones), an empty region's transparent zero, half cells to a float texel and back, integer cells
widened by the texture's signedness, a texture array's layer, the whole imageblock as
`[[threads_per_threadgroup]] * the lane scales` or the threadgroup's extent. `air.wg.barrier`'s flags 0 and 8 order
workgroup memory, as the translator's barrier semantics do. Refused (and so on the SPIR-V road, as before): a value
the analysis would read from a static initializer's global (meta's statics are not ported), an imageblock call in a
helper, an imageblock aliased onto the implicit one, a cell of more than one member, and, without the level views
below, a write at a level other than 0 (the road's rule since round 1).

Of the AIR cache's 7 explicit-imageblock kernels, as the plugin makes them without constants, `dogConv`,
`dogConvFused`, `lanczosHorizontalScale` and `lanczosVerticalScale` took the road first, CoreAnimation's
`variable_blur_downsample_compute(_agx2)` and `variable_blur_copy_base_mip_compute` with the level views below: all
7 reflections equal the translator's.

**Writes at a mip level chosen at run time** (CoreAnimation's variable blur). Metal writes a texture's `write(v,
coord, lod)` and a slice write to the level the call names; the translator wrote level 0 of the bound view whatever
the level, and the road refused any level but 0. Now the plugin gives a mipmapped storage texture, once, a storage
view of each level after the first in a run of heap slots (`nvmtl_vk_bindless_put_storage_run`,
`nvmtl_tex_level_word`), and the per-draw table's entry of texture n carries `first | count << 24` in its high word
(bound with the texture by the compute, vertex and fragment `setTexture`; `nvmtl_vk_bind_storage_levels`,
`nvmtl_address_snapshot`). With its capability bit 6 (`storage_level_views`) the translator writes level L through
the storage heap: level 0 the bound view, 1 to count the slot `first + L - 1`, past the count slot 0 (the typed dummy)
(`images::storage_level_image`, from `lower_write` and the slice write, whose region gate reads the level's view);
the road does the same when asked with `NVMTL_AIR_NIR_LEVEL_VIEWS` (1 << 26, `air_level_texture`). The cache tag is
`-lv1`; NVK's ABI stays 13 (an NVK without the bit refuses those writes, as before). `copy_base_mip` builds its
coordinates by inserting shifted lanes: `TileCoordinates::scale` (`native/ir/mod.rs`) gained arms for
`insertelement` (the larger of the vector's and the element's scales) and `extractelement` (the vector's), ported to
`air_ib_scale`. The level views follow the heap's storage binding (off with `NVMTL_NO_HEAP_STORAGE=1` or
`NVMTL_NO_ARGBUF_SAMPLERS=1`, then both roads write the bound view as before).

**The link of visible-function references without the translator** (`plugin/nvmtl_link_refs.h`). The translator's
link (`lib.rs specialize_linked_module` with references only: `specialize_visible_function_references`, the stub
rewrite, unresolved references, the dependency append with `disambiguate_named_types`, `disambiguate_local_globals`,
`sampler_state_nodes` and `register_dependency_samplers`, `visible_function_reference_symbols`, and
`native/inline.rs inline_direct_function_pointer_consumers` with the text inliner it runs) in C, line for line: the
text, and every error message, byte for byte. `nvmtl_link_stage` and `nvmtl_needs_visible_link` use it; the
translator links only a visible function table (`nvmtl_link_runtime`) and what the port declines (a byte past ASCII,
an inlined call whose argument is a constant expression or an aggregate), and the linked function says which
(`_linkTranslator`). `tools/test_link_refs.c` compares the two over the AIR cache's 910 modules with references and
dependency modules made from cached ones (every symbol, half, none, a module defining none): 5,150 comparisons, 0
different, none declined, RenderBox's `custom_fn` fragments (which the inliner changes) against 60 dependencies.

**Visible function tables linked without the translator** (`plugin/nvmtl_link_tables.h`). The translator's
`specialize_runtime_table_module` (`rewrite_runtime_table_lookups`, `ift_runtime::rewrite_runtime_intersection_tables`,
`specialize_visible_function_tables` with its flow through helpers and pointer-slot parameters, the dispatchers and
their type match, `drop_dead_table_lookups` with the null and sentinel comparisons, the deduplicating append, up to 8
rounds) in C, the linked text byte for byte; what it declines, every translator error among it, the translator links
(`_linkTranslator`). Three translator faults found on the way, fixed there and in the port: a lookup's GEP spelled
the pointer parameter's attributes (`readonly captures(none)`), which LLVM refuses to parse; a traced function pointer
passed on to a helper kept its lookup live through the 8 rounds ("lookup still live": `vft_h` and RenderBox's
`uber_fragment`), so the pointer-slot call now passes null for it; and a clashing quoted type name was renamed outside
its quotes (`%"struct.RB::Layer".linked0`). `tools/test_link_tables.c` compares the two links: 16 compared, 0
different (the cache's `k` kernels, `vft_k`, `vft_h`, `uber_fragment` with its 9 custom effects four ways), 10
declined, each a translator error. Of the cache's 4 functions with a table, the two `k` kernels and `uber_fragment`
(0c9c, with its recorded constants) link equal on the road; `uber_fragment` 867b has no candidate of its signature in
the cache (the translator: no matching function).

**simdgroup_matrix_8x8 on the road** (`air_mat8_*`). The translator's shuffle path
(`passes/air_calls/matrix.rs`): a `<64 x T>` is the lane's two elements (lanes 0 and 1 of the translator's vector,
the rest undef), loads and stores in both ABIs (`elements_per_row`, origin, transpose; stride and origin vectors),
`init_diag`, `init_filled`, and the multiply-accumulate as eight rounds of two shuffles and fused multiply-adds in k
order (keys `l & 0x16` and `l & 0x09`), in f32 unless every operand is half. A multiply of half A and B is the
translator's cooperative-matrix path and stays refused, as do bfloat and 8-bit floats and a matrix held in memory.
MPS's `MatrixFullyConnected_FP32_G13P` (made without constants, two cache files) takes the road; `_FP16_G13P` reads
function constants the cache holds no values for.

**Mesh and object stages without the translator** (`plugin/nvmtl_mesh_lower.h`). The translator's lowering
(`mesh_lower.rs`: `payload_len`, `record_stride`, `lower_mesh_linked`, `lower_object`: a mesh stage becomes a kernel
writing its blocks to buffer 30 and a generated vertex function `m2v_mesh_vs` reading them back, an object stage a
kernel writing records; direct, behind an object stage, or indirect) in C, byte for byte (`tools/test_mesh_lower.c`:
23 cases, 12 lowered the same, 11 refused by both). The translator's lowered kernels did not parse in LLVM (the entry's
unnamed values were left out of order); `name_numbered_values` now names them (`%N` to `%m2v.vN`), with a test, and
the port does the same. `nvmtlMeshVariant` lowers with the port when the road is on (the translator where it
declines) and makes the object kernel, the mesh kernel and the vertex function as `newFunctionWithName:` makes a
function (`nvmtl_mesh_stage_function`: `nvmtl_air_nir_lazy`, their SPIR-V made on demand by the `_meshText` branch of
`nvmtl_function_spirv`), so every stage of a mesh pipeline takes the road. The vertex function indexes buffer 30
with an index it loads from it: a kept-buffer question the port does not decide ("a buffer used, or indexed, in a way
not ported"), so its SPIR-V is made at the pipeline for the translator's answer, as for any such function; the
pipeline is the road's. The cache's `particle_gaussian_mesh` is refused by both lowerings: a vertex output gated by a
function constant, and its indirect variant reads `[[thread_position_in_grid]]`.

The level-view switch of the first draft (`NVMTL_NO_LEVEL_VIEWS`) and the plugin's read of `NVMTL_NO_BINDLESS_ALL`
went (the switch registry's ceiling): no new switch.

**Left, with what they take.**
- The kept-buffer port stays where round 18 left it (the owner's decision): it is why the 13 descriptor retries and
  the mesh vertex function's SPIR-V are made.
- The 57 reflections of functions made without constants that differ on a buffer's access: the translator reflects
  the buffer `Unused` because its specialized text no longer names the parameter in the entry (MPS's reductions pass
  it to a helper the specialization rewrites); deciding that is the translator's constant folding, which only the
  kept-buffer port's view follows.
- `particle_gaussian_mesh`: a vertex output gated by a function constant is a lowering of its own (in the translator
  and the port: the lowering would need the pipeline's constants), and its indirect variant a lowering of the grid
  position behind an indirect draw.
- `uber_fragment` 867b: no function of its table's signature is in the cache to link it with.

### Tested (round 20)

| test | what | tolerance |
|---|---|---|
| ib_whole_nt, ib_widen, ib_layer, ib_uint | the whole imageblock written without `[[threads_per_threadgroup]]` (half, half to float, a texture array's layer, ushort cells): every texel (fail with round 14's translator on the SPIR-V road) | exact |
| ib_whole_t, ib_scale2 | the whole imageblock with it (the lane scales; 2x2 cells per thread) | exact |
| ib_region, ib_rtsize | a constant 4x3 slice at an offset, a slice whose size a buffer gives; the texels outside keep their value | exact |
| ib_cross, ib_own | cells read across threads after a barrier (shared), and a thread's own cell (no slice write) | exact |
| sgmat_mac | four SIMD groups' D = A * B(transposed load) + C and A * diag(2) stored transposed, against the CPU's fmaf chain | bit for bit |
| PLUGIN_RUN_NO_LINK_XL=1 with r_linkpix, r_linksamp, r_linkctor, vis_k, vft_k, vft_h | the linked function's link not the translator's (fail with round 19's plugin) | as before |
| tools/test_link_refs.c | the plugin's link of visible-function references against the translator's, byte for byte | exact |
| lv_loop, lv_one, lv_array, lv_slice, lv_lanes | writes at a mip level chosen at run time: every level of a 16x16 texture in one dispatch (a loop over the levels), one level from a uniform (the others keep their bytes), a texture array's layer at a level, an imageblock slice written to a level (the downsample's write), cells whose coordinates are built a lane at a time (the copy's); every level's bytes from the CPU (fail with round 19's NVK on the SPIR-V road and with round 19's plugin, which writes level 0) | exact |
| ca_vblur_down, ca_vblur_copy | CoreAnimation's own `variable_blur_downsample_compute` and `variable_blur_copy_base_mip_compute` from the AIR cache (a metallib the harness loads with `PLUGIN_RUN_EXTRA_AIR`; skipped without it): the same bytes on both roads (FNV 265bd58197c390d6, d1d78b1e237e9b24); round 19's plugin fails them | exact |
| vft_k, vft_h | a visible function table of three linked functions in four slots, called directly, through a helper that takes the table and through a function pointer passed on (values from the CPU; round 19's plugin with `PLUGIN_RUN_NO_LINK_XL=1` fails them) | exact |
| r_mesh, r_mesh_ind, r_mesh_obj | a mesh pipeline drawn with `drawMeshThreadgroups`, with an indirect buffer, and behind an object stage's payload and grid: the plugin's lowering, every stage on the road (the driver's log says so; round 19's plugin fails them: its lowered kernels took the SPIR-V road), the same bytes on both roads | exact |
| tools/test_link_tables.c, tools/test_mesh_lower.c | the plugin's table link and mesh lowering against the translator's, byte for byte | exact |

The 10 `ib_*` tests, `sgmat_mac`, the 5 `lv_*`, `vft_k` and `vft_h` are `MUST_ROAD | NO_SPIRV`: round 19's NVK or plugin
fails them. The mesh tests are render tests on the road: the harness reads the driver's log for each mesh pipeline.

On the card at the round's last code (2026-11-30, `w27/cp-runs.sh`, `logs/r20-cp-runs.txt`; the four fault counters 0
before and after every run; WindowServer logged no GPU line): every test on the road 198 (twice and warm) and on the
SPIR-V road 197 (`r_handlechoice` is the road's only), `PLUGIN_RUN_CORRUPT=1` failing on both but the 4 refusal tests,
compute with buffer robustness 112 of 112 on both, `PLUGIN_RUN_NO_SPIRV=1` 182 with 16 whose SPIR-V is made for the
translator's kept-buffer answer (round 18's 13 descriptor retries and the 3 mesh tests' vertex function), 66 render
dumps the same on both roads (the mesh tests' among them); the tile, fetch-by-copies and amplified sets the same on
both roads (21 dumps); the marker trio, warm-up, kept-buffer warm-up, SPIR-V-road log line and crash scripts pass;
the round's 25 tests on both roads (failing under `PLUGIN_RUN_CORRUPT=1` but `ib_refuse`), the 13 linked and level
tests with `PLUGIN_RUN_NO_SPIRV=1 PLUGIN_RUN_NO_LINK_XL=1`; airrun 15 pass, 64 refused, 0 failed; nohw 9 of 9, fetch
off 4 of 4 on both, times 150 of 150 on both. `vft_k` and `vft_h` first passed corrupted (the flip of an input's top
exponent bit commutes with their doubling): their checks read the inputs as set up now, and the corrupted runs again
(`w27/cp/corrupt2-*`) fail every test but the 4 refusal tests. Host tests: `test_air_nir_plugin.py` 88 ok (with the
tile rewrite's, the references' and tables' links' and the mesh lowering's comparisons), refusal reasons 5 arms,
switch registry 0 problems; the translator's and the wrapper's tests 2,607 passed and the 26 known failures
(public-fixture counts, `$HOME` paths), the same 26 as round 14's.
Sweeps (`w27/sweeps.sh end`, `logs/r20/*-end.*`; the counters 0 before and after each): the cache 5,958 equal, 0
different, 4,854 refused (round 19: 5,955 and 4,857; the 3 more are CoreAnimation's variable-blur kernels; kept
buffers 269 decided, 0 different), 2 crashes as before; WindowServer 195 of 211 (192: the same 3 kernels), its
constant sets 26 of 26, CoreAnimation's 193 of 193, the desktop's 456 of 456; the plugin form 4,652 equal, 57
different (a buffer's access, left), 14 not reflected, 19 refused (round 19: 4,650 and 21; the 2 more are MPS's
`MatrixFullyConnected_FP32_G13P` in two files).

## Mesh outputs under constants, a table of uber_fragment's signature, an inexact conversion, rgb565, and the kept-buffer port again (round 21)

Round 21 takes what round 20 left refused or asked, and goes back to the kept-buffer port (rounds 16 to 18), exactly as
before: the translator's rule copied, never one of the road's own. This section was written while the round ran, part
of it on Linux while the Mac was away; "Tested" says what ran where.

- **Mesh outputs gated by function constants** (`particle_gaussian_mesh`). The mesh lowering now takes the pipeline's
  constants: the translator's `mesh_lower.rs` (`lower_mesh_linked_fc`, the wrapper's `nvmtl_lower_mesh3`) and the
  plugin's copy (`nvmtl_mesh_lower_text_fc`, with `plugin/nvmtl_fc_gates.h`, a standalone copy of the frontend's gate
  reading); `nvmtlMeshVariant` passes the function's constants to both. Its mode 0 lowers; modes 1 and 2 stay refused by
  both lowerings (`thread_position_in_grid` behind an object stage or an indirect draw). Found on the way and fixed: a
  mesh handle written `captures(none)` was not replaced, so every block was written to block 0 and an indirect draw's
  header was overwritten (a draw of 1.2 s, no fault).
- **A visible function table of `uber_fragment` 867b's signature** (three `texture2d<half>`, a `float2`, a `half4` and
  two device byte pointers): four functions of it written and linked by the plugin and by the translator, the same
  bytes; `vft_tex` hands three textures to a linked function on both roads. RenderBox's own render is not reproduced
  (its state is RenderBox's).
- **The fraction a multiview fragment lost** (round 19's note) was not multiview's: the NAK pass that turns an unsigned
  conversion into `fadd(0x4B000000 | x, -2^23)` built the add inexact, and fast math folded a following `+ 0.125` into
  the constant. `nvk/nvk-u2f-exact.patch` builds it exact (in the 3.0 chain before `nvk-air-nir`).
- **`unpack_unorm565_to_float` and `_to_half`** (two of MoltenVK's functions). Metal's specification gives the
  conversion (c / 31 and c / 63) but not which bits are x, y and z, and Apple's compiler of today leaves
  `air.unpack.unorm.rgb565` to the GPU's backend. Apple's own AIR runtimes of macOS 10.14, on this Mac in the 10.14.6
  installer (AMD's `runtime.amdil.bc`, Intel's `runtime.igc64.split`), define it: x in bits 0 to 4, y in 5 to 10, z in 11
  to 15, the order the translator's pack already had. Both roads now unpack it the same way: the translator's
  `lower_unpack_rgb565` (the operand widened to 32 bits, each field shifted, masked, converted and divided by 31, 63, 31,
  a half result narrowed after, as its `rgb10a2` unpack), the frontend's `air_pack` the same in NIR. The division by a
  constant compiles to the product with the rounded reciprocal, as Apple's AMD runtime writes it; the card checks all
  65536 values against that on both roads.
- **Kept buffers, a disabled buffer argument** (part C1a). The translator binds a buffer argument its function constant
  disables to a zero Private variable: every read through it becomes a constant and it is no root its wrapper keeps.
  The port refused any use of such an argument; it now follows GEPs, casts, selects and phis of the argument alone,
  loads through them and the value handed to a defined helper (`air_k21_zero_uses`), and never decides from it.
- **Kept buffers, a helper past the plan's budget** (part C1b, as RenderBox's `composite_color` is: a blend switch of
  about 50 cases). `emit_function` plans no function of more than 128 blocks with its switches lowered (or blocks times
  branching blocks over 4096): it emits the source blocks with inferred merges, `inline_all_emitted_helpers` splices
  them at the call, and the finish fold (`prune_constant_cfg`) folds what the call's constants decide. Where every
  block left ends in a branch to one block, the spliced region is a straight line, the construction takes no function
  and the caller keeps its plan and its phis: for the kept decision the helper is what a one-block helper is.
  `air_k21_build` reads such a helper (plain values only, a load only where the function-constant folding substituted
  it, one return, forward branches, its switches lowered as `emit_function` lowers them, the budget's two counts) and `air_k21_folds` runs the fold at each call, round by round
  as `prune_constant_branches_impl` does, over the value forms the fold reads and that were looked at in the
  translator's modules (32-bit constants, comparisons, and, or, xor, lshr, add, sub, mul, and/or of booleans, a 32-bit
  select, zext and sext of a boolean, a phi whose incomings left are one constant, an extract the splice elides down the
  argument's insert chain). A value it does not read is no constant, so the translator folds at least what the port
  does. Anything else (a pointer parameter, a call of a defined function, a switch the translator keeps an `OpSwitch`,
  a caller that is a one-block helper) asks the translator as before. The debug line reports these as `part 7`.
- **The same, on the Mac, with the desktop's real functions** (part C1b, continued). RenderBox's `mask_color` calls
  `composite_color` through `composite`, a helper with branches that hands it its `ShaderState` parameters.
  `inline_selected_helpers` splices only the entry's calls, so `composite` first and then the call its body brought,
  whose arguments are by then the entry's values (the parameters remapped to the call's arguments, the elided extracts
  to their objects). `air_k21_folds_up` reads the fold at every chain of calls from the helper up to the entry, and a
  parameter or an elided extract of a spliced caller resolves as the splice resolves it. Where the call's constants
  leave a selection on a runtime value (`composite_color`'s last one, the opacity test under `floating_point_color`),
  `air_k21_selection` keeps it when it is a selection of its own on the helper's graph, a triangle or a diamond that no
  block outside enters: `infer_branch_merges` gives it its merge by its first arms (the two targets exit to one block,
  or one exits to the other), nothing else can take that merge, the emitter writes it before the branch and the fold
  keeps it, so the header is owned and the construction still takes nothing. A select of booleans on a constant
  condition is folded as `forward_eval` folds an `OpSelect`. All six of the desktop's `mask_color` records are decided,
  the same as the translator.

Still asked or refused after this, each with the first condition it stops at: RenderBox's gradients (the desktop's
`primitive_gradient`, `accumulator_gradient`, `alpha_effect`; the translator's construction takes nothing in any of
them) at four helpers with an `unreachable` default (`Gradient::color`, `fold_value`, `value`, `primitive_shape`: the
planner's handling of a block that ends in `unreachable` is not in the port), then the pointer parameters and pointer
phis of `Gradient::color` and `sample_stops_binary`; `accumulator_shape` and `alpha_effect` at "a merge selections share
that are not nested"; `primitive_image`'s one asking record at a disabled argument read in `primitive_distance`;
CoreAnimation's `fixed_frag_lpf_cpf` (WindowServer's one retry at boot) at its `has_dest_2` gate, a phi in the static
initializer that the translator does not know either, then at `point_coord`, then at "more than 128 blocks" (the
entry); the mesh pipeline's generated `m2v_mesh_vs` at buffer 30's byte-addressed loads; the 57 reflections made
without constants; MPS's 16 Winograd kernels (a `void` threadgroup pointer whose length the translator takes from its
pointee typing); instance acceleration structures.

### Tested (round 21)

| test | what | tolerance |
|---|---|---|
| r_mesh_inline, r_mesh_inline_ind, r_mesh_fc, r_mesh_fc2, r_mesh_fc_ind | mesh pipelines whose outputs function constants gate, direct and indirect, both roads (round 20's plugin and translator fail 3) | as r_mesh |
| tools/test_mesh_lower.c | the plugin's mesh lowering with constants against the translator's: 47 compared, 0 different | exact |
| vft_tex, tools/test_link_tables.c | a table of the 867b signature: 7 compared, 0 different; three textures through a linked function | exact |
| r_amp_frac, u2f_frac | the fraction after an unsigned conversion (fail with round 20's NVK) | exact |
| r_k21 | a disabled buffer argument read through a helper, a select and loads: decided by the road, no SPIR-V made | 1e-6 |
| kept-port-stress/gen_chain.py, run_chain.sh | 156 modules written as LLVM text (60 by hand, 96 random helpers), the port against the translator, on Linux: where the port says a helper is a straight line (85), the translator's construction took no function, its module keeps only the conditional branches outside that helper (the caller's own: none for a one-block caller, one for a selection or a loop, two with a helper with a selection in between) and the kept answer is the same; 69 refused (in 40 of the random ones the translator's construction does take the function; one is a selector that is a literal only once two helpers are spliced, which the translator folds and the port does not read); 17 of the modules declare two function constants in the form Apple's compiler gives them (the constant's global, its initializer's and the static initializer; written by hand, not that compiler's output) and run with the request's values: the selector, a structure's field, a boolean parameter and the arm a call is in out of the constants, and the helper reading the constants itself; 0 failed | exact |
| r_k21b | a helper of 52 cases on a field the entry fills from a function constant (Apple's compiler passes the field as an `i32`): decided by the road, no SPIR-V made, the same bytes on both roads; the round's C1a NVK asks | 1e-5 |
| r_k21c | `mask_color`'s shape: that helper called through a helper with a selection, the field passed on through its parameter, a selection left after the switch on the buffer's values: decided by the road, no SPIR-V made, the same bytes on both roads; the C1b NVK written on Linux asks | 1e-5 |
| gen_chain.py, run_chain.sh, on the Mac | 170 modules (the Linux set, the splice through a caller with branches: a parameter, two calls, a structure passed on, its field extracted, rebuilt; selections left: triangles either way, two in a row, a diamond; a select of booleans; and the shapes refused: a block entered from outside, a diamond into the switch's merge, a value read from memory): failed 0, decided 95 (the translator's construction took nothing in each, its module held exactly the branches outside the helper and the selections left), refused 73 | exact |
| the desktop's `mask_color` (6 records) | decided by the frontend, the same as the translator (3 through `composite`, 3 with `composite_color`'s opacity selection left); the translator's construction takes nothing in any | exact |
| unpack565 | `unpack_unorm565_to_float` and `_to_half` of all 65536 values, the half stored as half: the CPU's bytes on both roads; NVK without it refuses it | exact |

On the card at the round's last code (2026-11-30, `w28/cp-runs.sh`; the four fault counters 0 before and after every
run; WindowServer logged no GPU line): 209 tests on the road and 208 on the SPIR-V road, twice and warm; under
`PLUGIN_RUN_CORRUPT=1` all fail but the 4 refusal tests; robust compute 115 of 115 on both; without SPIR-V 188, and 21
whose SPIR-V is made for a kept-buffer answer (the 13 descriptor retries and the 8 mesh tests, the generated vertex
function's answer); 74 render dumps the same on both roads; the tile, fetch-by-copies and amplified sets the same; the
marker, warm-up, log-line and crash scripts passing; the round's 12 tests on both roads and failing corrupted.
Host tests: 88 checks (the mesh lowering with constants compared, 47, 0 different), 5 refusal arms, the switch
registry with 0 problems. The translator's tests: 2612 passed and the 26 known failures. Sweeps (`w27/airsweep`, the
round's last NVK): the cache 5,960 equal and 4,852 refused, 2 crashes (round 20: 5,958
and 4,854: the two rgb565 functions), its 269 kept answers decided the same as the translator; WindowServer 195 of 211
(6 decided); the constant sets 26 and 193 equal; the desktop's 456 records equal, 43 asking, 7 decided by the frontend
(round 20: 49 asking, 1 decided); the plugin form 4,652 equal, 57 different (the reflections made without constants), 14
not reflected, 19 refused; no kept answer different anywhere. The fault counters stayed 0.

## RenderBox's gradients through byte cursors, buffers decided kept, and the mesh pipeline's generated vertex function (round 22)

Round 22 takes the three pieces of the kept-buffer port round 21 left (RenderBox's gradients, CoreAnimation's
`fixed_frag_lpf_cpf`, the mesh pipeline's generated `m2v_mesh_vs`), each the exact copy of the translator's decision,
never a rule of the road's own. At its start 43 of the desktop's 456 recorded functions still had their SPIR-V made
once for a kept-buffer answer; at its end 13 do.

- **A switch whose default is a block of `unreachable` alone** (Apple's compiler writes one when the cases cover every
  value of the selector: RenderBox's `Gradient::color`, `fold_value`, `value`, `primitive_shape`). The translator plans
  it as any switch (`infer_switch_merges` and `normalize_one_switch_bypass_merge` read the live targets only,
  `selection_merges` cuts the edge to it); the port does the same where the post-dominators without the cut agree.
- **Cases leaving through a block they share** (`Gradient::value`): the translator's plan clones that block for each
  case but the last (`privatize_switch_case_continuations`), and the port does.
- **A raw buffer's byte cursors in pointer phis and selects** (`Gradient::color`'s loop over its small stops,
  `sample_stops_binary`'s search over the large ones). The translator makes such a buffer raw (a load of another type
  than i8 through a byte GEP, propagated over the calls) and lowers the phis and selects to byte offsets
  (`emit_raw_pointer_phi`, `emit_raw_pointer_select_index`). The port reads the class where that is the emitter's path,
  condition by condition (one parameter root it surely binds raw, the earlier phi handlers declining, a back edge's
  offset named when its value is emitted, no network pointee, the cursors used only as addresses), and walks the access
  chains through the offsets, their ids counted as the raw form writes them. `Gradient::color_out`'s select of its
  Tables' two arrays takes `record_selected_storage_pointer`'s path; its buffer stays asked.
- **A helper called in a selection's header** (`fold_value` in `Gradient::color`'s switch block): the splice's
  continuation takes the header's `OpSelectionMerge` whole.
- **Buffers decided kept.** Until now the port decided "not kept", and "kept" only for round 12's and round 17's
  shapes. Now part 1 decides a raw unsized device buffer kept where one of its loads surely stays in the translator's
  module (its block survives `prune_constant_cfg`: no branch on its way that `forward_eval` can make constant; its value
  reaches a branch's condition, so DCE keeps it) and that load's access chain is surely indexed with data (a value
  computed from a buffer's load by instructions `forward_eval` never makes constant). `sample_stops_binary`'s loop is
  such a load: the large stops are kept, as the translator keeps them, and the road reads them through their
  descriptor without asking.
- **Switches sharing a merge side by side** (`accumulator_shape`): inside one outermost sharer, every sharer gets a
  merge of its own from `unique_selection_merges`, as nested ones do.
- **`m2v_mesh_vs`**: round 12's sure rule through an integer comparison and a select, and loads of 16- and 32-bit
  components through byte GEPs of the buffer (the translator's raw form reads them out of its words). The 8 mesh tests
  make no SPIR-V any more; the harness no longer counts the Metal mesh function object (never translated) as made.

Still asked after this, each with what it waits for: RenderBox's Tables (5 of the gradient records ask it; the
translator does not keep it because its block is a structure of fixed arrays with no runtime array; deciding that
needs the block's type as `stage_input` makes it: the parameter raw by none of `infer_raw_buffer_params`' rules over its
whole call component, its pointee as `pointer_pointees.rs` votes it, no record array; its index is data that can pass
the arrays' end, so a wrong answer would read unchecked memory); `alpha_effect` (a helper taking a texture and a sampler,
with locals punning halves into floats and a union parameter); `primitive_image` (its disabled noise texture handed to
`Image::sample`); `fixed_frag_lpf_cpf` (its entry of 1,875 blocks is past the planner's budget and the translator
constructs it, `construct: selected=1`; the copy would be the translator's relooper and construct-tree, about 11,500
lines of it, and its buffer 7 is not kept for the same block-type reason as the Tables); the path vertex functions'
cursors of typed (not raw) buffers; the 57 reflections made without constants; MPS's 16 Winograd kernels; instance
acceleration structures.

### Tested (round 22)

| test | what | tolerance |
|---|---|---|
| r_k22a | a helper whose switch covers every value of its selector (its default a block of `unreachable`): decided by the road, no SPIR-V made, the same bytes on both roads; the NVK before asks | 1e-5 |
| r_k22b | `Gradient::value`'s shape, a case tail shared on the way to an early return: likewise | 1e-5 |
| r_k22c | `Gradient::color`'s shape: a call in a switch's block, a byte cursor walked through a constant buffer of stops by a stride the constants decide, a select of two arrays of a disabled buffer, switches sharing a merge side by side: not kept, decided by the road, no SPIR-V made, the same bytes on both roads; the NVK before asks | 1e-6 |
| r_k22d | `sample_stops_binary`'s search over a device buffer of stops, its count read from another buffer: kept, decided by the road and read through its descriptor, no SPIR-V made, the same bytes on both roads; the NVK before asks | 1e-6 |
| the 8 mesh tests (r_mesh ... r_mesh_fc_ind) | `m2v_mesh_vs`'s buffer 30 decided kept by the road: no SPIR-V made, the same bytes on both roads; the NVK before makes it | as r_mesh |
| kept-port-stress/gen_chain.py | 185 modules (the round's dead defaults and shared case tails added): failed 0 | exact |
| kept-port-stress/gen_byteview.py | 9 modules of byte-addressed loads (6 decided with the translator's words, 3 refused): failed 0 | exact |
| kept-port-stress/gen_cursor.py | 13 modules: cursor loops not kept (a constant step, a merge phi, a cast back edge, a constant buffer), kept (a step read from a buffer, the binary search at two strides), a call in a header with switches side by side, decided the same as the translator; refused: a phi of two roots, a back edge's select not of the phi, a phi of typed GEPs (not surely raw), a cursor passed to a helper, a pointer read from memory | exact |
| RenderBox's gradient records (the desktop's 36) | 30 decided by the frontend, the same as the translator (11 of `Gradient::color`'s small stops not kept, 16 large stops kept, the 3 of `accumulator_gradient`); 6 still ask (5 the Tables, `alpha_effect`) | exact |

On the card at the round's last code (2026-11-30, `w29/cp-runs.sh`; the four fault counters 0 before and after every
run; WindowServer logged no GPU line): 213 tests on the road and 212 on the SPIR-V road, twice and warm; under
`PLUGIN_RUN_CORRUPT=1` all fail but the 4 refusal tests; robust compute 115 of 115 on both; without SPIR-V 200, and 13
whose SPIR-V is made for a kept-buffer answer (the descriptor retries; the 8 mesh tests no longer); 78 render dumps the
same on both roads; the tile, fetch-by-copies and amplified sets the same; the marker, warm-up, log-line and crash
scripts passing; the round's 4 tests on both roads and failing corrupted, and with the 8 mesh tests without SPIR-V.
Host tests: 88 checks, 5 refusal arms, the switch registry with 0 problems. The translator's tests (unchanged this
round): 2612 passed and the 26 known failures. Sweeps (`w27/airsweep`, the round's last NVK): the cache 5,960 equal
and 4,852 refused, 2 crashes, its 270 kept answers decided the same as the translator (269 before), 176 asking;
WindowServer 195 of 211 (6 decided); the constant sets 26 and 193 equal (CoreAnimation's: 2 decided, 31 asking);
the desktop's 456 records equal, 13 asking, 37 decided by the frontend (round 21: 43 and 7); the plugin form 4,652
equal, 57 different (the reflections made without constants), 14 not reflected, 19 refused; no kept answer different
anywhere. The fault counters stayed 0.

## RenderBox's Tables, alpha_effect, primitive_image, the path vertex stages and CoreAnimation's gates (round 23)

Round 23 takes what round 22 left of the kept-buffer port on the desktop, in five pieces, each the exact copy of the
translator's decision. At its start 13 of the desktop's 456 recorded functions had their SPIR-V made once for a
kept-buffer answer; at its end 1 does, CoreAnimation's `fixed_frag_lpf_cpf` (WindowServer's one retry at boot), for a
reason the port cannot copy (below).

- **A block of no runtime array** (RenderBox's Tables: two fixed arrays of halves per transfer function, indexed with a
  colour's bits). `kept_roots` keeps only a root whose block holds a runtime array, so the answer is the block's type
  as `stage_input` makes it: the emitter's pointee for the parameter (`pointer_pointees.rs`), the parameter raw by none
  of `raw_buffer.rs`' rules over its whole call component, no record array. `air_k23_no_rta` decides there and nowhere
  else, and `k23_block_check.py` compares the block with the translator's own module on every record it decides (the
  cache 6, WindowServer 2, the desktop 6: none different). Round 12's "surely not kept" rule now decides only where this
  types the block: a written module (a load wider than the member its GEP points at, which makes the buffer raw) showed
  it answering "not kept" where the translator keeps.
- **Textures and samplers passed to helpers** (`alpha_effect`): a helper's parameter that is the same argument at every
  live call is that argument (`air_k23_handle_aliases`).
- **A disabled texture sampled in a helper** (`primitive_image`'s noise texture): the translator binds it to a zero
  pointer and folds its sample to a null result (`lower_null_texture_result`), no data; `air_k23_null_texture` follows it
  into the helpers.
- **The path vertex stages** (iconservicesagent's `path_edges_vertex` and four more): their buffers raw by
  `infer_raw_buffer_params`' source-count and vector-load rules, `raw_only_induction_phi` (`air_k23_raw_induction`), a raw
  buffer whose layout's first member is a scalar, a branch's survival on `forward_eval`'s Bottom and on known constants
  (`air_k22_alive`, `air_k23_eval`), and `prune_constant_cfg`'s drop (`air_k23_dead`).
- **Gates the translator keeps** (`fixed_frag_lpf_cpf`'s `dest_2` and `point_coord`; a gated argument was the first stop
  of 32 functions over the sweep lists): a gate the static initializer computes through a phi has no value for
  `static_init_int_global_values`, so meta's fragment parse binds the argument as its kind, whatever the gate's value at
  run time, a system value excepted (dropped: `stage_input`'s ZeroValue, which `const_zero` makes an `OpUndef`). The port
  takes such arguments (`air_k23_kept_gate`); the road now binds a dropped system value as an undef where it read the
  real one (r_k23e: points drawn with a gated point coordinate gave other bytes than the SPIR-V road).

**`fixed_frag_lpf_cpf` stays asked.** Its entry (546 blocks; 2,568 once `inline_pointer_select_consumers` splices the
helpers the entry passes function-constant-gated pointer selects to) is past the planner's budget: emitted without a
plan, then constructed by `reloop_nest` (2,361 blocks in, 4,086 out). Measured on its record, the answer (buffer 8 kept,
buffer 7 not) does not read the constructed function: buffer 7 (the GammaLUTs) is not kept by its block type, two fixed
arrays; buffer 8's index reaches the constant buffer's loads through arithmetic the nesting keeps. But which module
answers depends on the construction succeeding. Were it to fail, the translator would build every buffer raw
(`construct_raw_relooper`: buffer 7 a word array, a runtime array, its uses not pruned), then try the wrapper's retries
by the error's text. Made to fail with a scratch hook (never shipped), that next attempt refuses a constant-buffer cursor
passed to `apply_color_opcode_noinline` and no module is made, so today's answer is the first tier's. Whether the
construction succeeds is decided by its input, the translator's own emitted entry, instruction by instruction
(`repair_dominance` refuses a pointer or image value whose dominance the nesting breaks, the relooper bails on values it
cannot spill, `owned_cfg` checks every instruction). The road makes no such function, and an exact copy of it would be
the translator's emitter and passes for the whole UberShader rewritten in C, not a port of a decision; proving the
other way round, that every later attempt fails, needs the raw emitter's first error and its text, the same emitter
again. So that record asks the translator once, as before.

### Tested (round 23)

| test | what | tolerance |
|---|---|---|
| r_k23a | RenderBox's `Gradient::color_out` shape: the Tables passed to a helper that picks one array by a run-time mode and reads it at an index of data: not kept, decided by the road, no SPIR-V made, the same bytes on both roads; the NVK before asks | 1e-6 |
| r_k23b | `alpha_effect`'s shape: a texture and a sampler handed to a helper Apple's compiler does not inline, beside the Tables: likewise | 2e-3 |
| r_k23c | `primitive_image`'s shape: a disabled noise texture sampled in a helper under a state bit: likewise | 2e-3 |
| r_k23d | the path vertex stages' search, as a fragment: a raw buffer of segments searched through a pointer phi, its middle's offset data: kept, decided by the road and read through its descriptor, no SPIR-V made, the same bytes on both roads; the NVK before asks | 1e-5 |
| r_k23e | `fixed_frag_lpf_cpf`'s gated arguments as a point draw: a point coordinate under a gate computed through a phi (true by the constants), which the translator binds to an undef, and two buffers beside it (one not kept, one kept): decided by the road, no SPIR-V made, the same bytes on both roads; the NVK before asks, and the road's binding before wrote other bytes | 1e-6 (z and w not checked: the dumps compared) |
| kept-port-stress/gen_tables.py | 26 modules of fixed-array blocks and their refusals (raw by widening, record arrays, layouts, selects, textures): 9 decided the same as the translator, 17 ask, failed 0 | exact |
| kept-port-stress/gen_nulltex.py | 12 records: a disabled texture sampled, read or passed on (7 decided the same as the translator), its value used as an index, mixed with a bound one or queried (5 ask) | exact |
| kept-port-stress/gen_path.py | 10 records of cursors and searches over raw buffers (6 decided the same as the translator, 4 ask: typed cursors, a layout's array) | exact |
| kept-port-stress/gen_gate.py | 18 records: each kind of argument under a gate computed through a phi (15 decided the same as the translator; the array of textures asks); the NVK before asks all | exact |
| the desktop's 13 asking records | 12 decided by the frontend, the same as the translator (the Tables 5, `alpha_effect`, `primitive_image`, the path stages 5); `fixed_frag_lpf_cpf` asks | exact |
| the earlier sets, with the round's last NVK | gen.py 37 decided, gen_fc.py 56, gen_call.py 5, gen_chain.py 185 modules, gen_cursor.py 13, gen_byteview.py 9: none different, none failed | exact |

On the card at the round's last code (2026-12-01, `w30/cp-runs.sh`; the four fault counters 0 before and after every
run; WindowServer logged no GPU line): 218 tests on the road and 217 on the SPIR-V road, twice and warm; under
`PLUGIN_RUN_CORRUPT=1` all fail but the 4 refusal tests; robust compute 115 of 115 on both; without SPIR-V 205, and the
same 13 whose SPIR-V is made for a kept-buffer answer (the descriptor retries); 83 render dumps the same on both roads;
the tile, fetch-by-copies and amplified sets the same; the marker, warm-up, log-line and crash scripts passing; the
round's 5 tests on both roads, failing corrupted and passing without SPIR-V. Host tests: 88 checks, 5 refusal arms, the
switch registry with 0 problems. The translator's tests (unchanged this round): 2612 passed and the 26 known failures.
The kept-port-stress sets with the round's last NVK: none different, none failed. Sweeps (`w27/airsweep`, the round's
last NVK): the cache 5,960 equal and 4,852 refused, 2 crashes, its 274 kept answers decided the same as the translator
(270 before), 164 asking; WindowServer 195 of 211 (8 decided); the constant sets 26 and 193 equal (CoreAnimation's: 2
decided, 31 asking); the desktop's 456 records equal, 1 asking, 49 decided by the frontend (round 22: 13 and 37); the
plugin form 4,652 equal, 57 different (the reflections made without constants), 14 not reflected, 19 refused, 10
decided; no kept answer different anywhere. The fault counters stayed 0.

## Framebuffer fetch read directly with fetch off (plan-2, 3.0.49)

The road changed in one place. With framebuffer fetch off (WindowServer, or `NVMTL_NO_FBFETCH=1`) and copies off, a
fragment that reads `[[color(n)]]` used to read the zeroed dummy image (`fetch_zero`) on both roads. Now it reads the
open pass's own colour attachment (`nvmtl_fetch_direct_on`, plugin/nvmtl_vk.c): the plugin asks the frontend with
`NVMTL_AIR_NIR_FETCH_COPY` (version 13) as it does for fetch by copies (`nvmtl_vk_fetch_texture_active` in
`nvmtl_air_nir_flags` and `nvmtl_air_nir_fetch_ok`), so the road's module reads a sampled 2D image at set 3, binding
192 + n, at the pixel, the same module as the SPIR-V road's rewrite (`nvmtl_spirv_fetch_to_texture`); the pipeline's
`fetch_direct` mask then makes the draw bind the pass's colour views there (`nvmtl_fdirect_set`, `GENERAL`) behind the
by-region barrier with a shader read as its destination access, and split small triangle lists. An NVK older than
version 13 leaves such a pipeline to the SPIR-V road. `NVMTL_FETCH_DIRECT=0` gives the zeros again; NVK, its ABI (13),
the frontend and the translator do not change. Tests: tools/fetch-direct (both roads), plugin_run's `r_fetch`,
`r_fetch_mrt`, `r_fetch_noatt` and `r_rog` with `NVMTL_NO_FBFETCH=1` (their references now read the attachments).
docs/notes/plan2-progress.md has the measurements.

## The moved frontend on macOS, ray queries, MPS's Winograd kernels and kept buffers by the frontend's own analysis (round 24)

Round 24 began with the frontend at `src/compiler/air` (since 9362ea21) built for macOS for the first time, then took
Isaac's order of 2026-12-01: first what breaks, then what covers, then what cleans.

**The moved frontend on macOS.** `build/build_nvk.sh` with the 3.0 chain (`nvk-air-nir`, then `mesa-air-runtime`) builds
`air_to_nir.c` into `libvulkan_runtime.a` (nothing of it in `src/nouveau`), warnings 0; `libvulkan_nouveau.dylib` exports
`nvmtl_air_to_nir_v1`, `nvmtl_air_nir_version_v1`, `_serialize_v1`, `_deserialize_v1`, `_clone_v1` and `_free_v1`, and
the plugin finds them (`nvmtl_vk.c`'s `dlsym` of the library). The plugin set gave what 3.0.49 gave: 218 on the road,
217 on the SPIR-V road, robust compute 115/115 on both, 83 render dumps equal.

**What breaks: instance acceleration structures.** The 13 cache functions with one (VFX's DDGI and ray-traced lighting)
were refused by the road at the argument; the SPIR-V road makes all 13 (the line in "Phases" that said both refused was
stale: NVK's rung-3 ray queries traverse in software and the translator lowers Metal's intersector to
`SPV_KHR_ray_query`). The frontend now reads them as `ray_query.rs` lowers them:
- meta's role (meta/mod.rs:741-747, 954-970): a shadow when the module's text names an intersection, bound at its buffer
  slot; the structure is the descriptor's first 8 bytes NVK reads, which for the plugin's storage-buffer binding are the
  address the table holds for that slot. A structure no intersection names is `KernRole::Other` (bound to nothing).
- intersection function tables are bound to nothing; the lowering reads no table and no payload, so a table (an
  argument, `air.get_null_intersection_function_table`, phis and selects of them) may only reach an intersection's table
  operand.
- `air.intersect.<family>` (ray_query.rs:1262-1597): the family parsed as meta/intersections.rs parses it, its argument
  count and result fields checked, the ray flags of `ray_flags` from the call's cull, opacity and accept-any operands,
  `rq_initialize`, a loop of `rq_proceed` confirming every triangle candidate, then the committed type: a triangle gives
  the fields (distance, primitive, geometry and instance IDs, barycentrics, front face, world-space vectors), anything
  else the null aggregate; the user instance ID is the word of the instance user-ID table (set 0, binding 31, the
  plugin's slot 31) at the instance's index. NIR's `rq_*` intrinsics are those `spirv_to_nir.c` makes of
  `SPV_KHR_ray_query` (a function variable of `uint64` marked `ray_query`).
- the reflections `AccelerationStructureShadow` and `IntersectionFunctionTable` as reflect/mod.rs gives them.
- a guarded load of a vector of no power-of-two size (a `float3` through a pointer loaded from memory) is read one
  volatile component at a time: NAK merges such loads and its predicated-load pass then took a `vec3` whole to
  instruction selection ("Invalid memory load/store size"), and NVK made no pipeline of seven VFX kernels.
Of the 13, made as the plugin makes them without constants, 10 take the road with reflections equal to the
translator's; `vfx_ddgi_border`, `vfx_ddgi_update` and `vfx_debug_ddgi` read `probe_grid`, a constant VFX gives (they take
the road when made with it).

**What covers: MPS's 16 `cnnConvWinograd_*` kernels.** All 16 stop first at a `void` threadgroup pointer with no length.
The translator's default length is its typing of that pointer: 14 raw (`uint[2048]`, 8 KiB: their helpers read it as
float, half, float2 and half2), 2 typed (`half[512]`, 1 KiB); measured with a scratch translator, that typing reads its
native IR after its own text normalizations and inlining (loop pointer phis it does not root at the parameter), which is
not copied here. Given lengths (as a dispatch after `setThreadgroupMemoryLength:` asks), all 16 stopped next at Apple's
GPU matrix multiply-adds `llvm.agx2.f32matmad4x4.v2f32` (12) and `...8x8...` (4), now ported (matrix.rs:2115-2203
`lower_agx2_matmad`: lane-owned 2-element fragments, shuffles and fused multiply-adds). ABI version 14: a refusal for want
of such a length says so (`NVMTL_AIR_NIR_RES_TG_UNSIZED`); the pipeline without lengths stays on the SPIR-V road, and
every threadgroup-memory variant a dispatch asks for is asked of the road (`nvmtl_air_nir_variant_sized`), which needs no
typing once the length is known.

**What cleans: kept buffers and the reflection, by the frontend's own analysis** (Isaac's choice of 2026-12-01 18:03Z,
over the exact copy, for these two answers only).
- Kept buffers: every buffer the frontend indexes with data (`air_descriptor_candidates`, its own reading of the AIR) is
  kept as a bounds-checked storage-buffer descriptor of 32-bit words, except the ones the ported rules prove the
  translator does not keep (`pre_sure_not`); the plugin no longer asks the translator's module (the descriptor retry is
  gone wherever this decides). The sweeps sort every function by direction against the translator's module: a buffer
  the translator keeps and the frontend does not is a bug (KBUG), one the frontend keeps and the translator does not is
  debt (KDEBT).
- Reflection: a buffer passed only to helpers that do not read it is reflected `Unused` by the translator where its text
  inliner (native/inline.rs, `lower_resource_object_fields`) splices the helper before `refine_buffer_access_from_entry`,
  and `ReadOnly` where it does not; which helpers it splices is not ported, so such a function is not reflected by the
  frontend and the plugin takes the translator's reflection (exact). This is where the 57 reflections made without
  constants differed.
- A buffer kept that way that no ported rule decided goes back to the descriptor retry where it is stored to, read as
  64-bit values or has a pointer into it used as a value (`air_ssbo_doubt`): the translator's element form (64-bit
  elements, members of mixed widths, a guarded store) decides what an access at the buffer's end does there, and with
  32-bit words plugin_run's `r_kept`, `r_kept_mixed` and `r_kept_guarded` differed at the end.

Measured with the round's last NVK (`airsweep` with `AIRSWEEP_KEPT_ALL=1`, logs of the sweeps tagged `end`):

| list | functions | bugs (the translator keeps, the frontend not) | debt (the frontend keeps, the translator not) | asking the translator's module (before, round 23's NVK) | reflections different (before) | the translator's reflection taken |
|---|---|---|---|---|---|---|
| the AIR cache | 10,814 | 0 | 97 functions, 97 buffers | 1 (164) | 0 (0) | 191 |
| WindowServer's | 211 | 0 | 0 | 0 (5) | 0 (0) | 4 |
| WindowServer's constant variants | 26 | 0 | 3 | 0 (3) | 0 (0) | 0 |
| CoreAnimation's and RenderBox's records | 193 | 0 | 4 | 0 (31) | 0 (0) | 0 |
| the desktop's records | 456 | 0 | 1 (`fixed_frag_lpf_cpf`) | 0 (1) | 0 (0) | 0 |
| made without constants (plugin form) | 4,742 | 0 | 8 functions, 10 buffers | 2 (37) | 0 (57) | 75 |

Two functions of the cache's that kept the same buffers kept them in another element form (`debug_light_indices_8` and
`_16`: the translator's 8- and 16-bit elements, the frontend's words, read only, the same bytes: NVK checks each
component against the range rounded up to 4 bytes). The three still asking: `textFragment` (and its cache entry
`textFragment_watchPreview`), a pointer into an own-kept buffer used as a value, for which the translator's module is
not made (it errs, as in 3.0.49; round 26 found the SPIR-V road makes the pipeline from the module as emitted, where this
said neither road did; its reflection is now the translator's, as the frontend refuses its reflection too), and `custom_mesh_vert`, refused by the road after the retry as in 3.0.49. The
desktop's records need no SPIR-V any more (the one asking was `fixed_frag_lpf_cpf`).

**Raster order groups (design).** `tools/vk-interlock/win` and docs/notes/rog-design-windows.md: the fragment-ordering
test through the Vulkan loader on NVIDIA's own driver, with granularity probes (2x2 quad, 8x8 and 16x16 tiles, samples),
timings, and the pipelines' internal representations and cache data, for Isaac to run on Windows. Nothing ran on the Mac.

### Tested (round 24)

| test | what | tolerance |
|---|---|---|
| tools/air-nir/rt `card` | rt_trace: two triangle structures and an instance structure of three instances (rotated, scaled, moved, masked, user IDs, one counter-clockwise), 48x48 rays: all, two masks, cull back and front, forced non-opaque, accept any, opacity cull, opacity cull with forced non-opaque, skipped triangles; rt_gated (VFX's shape: a helper object, a gated intersection function table, a payload, a phi of two calls) with the null table and with a table; rt_unused; rt_ptr3 (a float3 and a half3 through pointers loaded from a buffer) | 1e-4 distance, 2e-4 barycentrics against the CPU; the two roads' outputs byte for byte |
| tools/air-nir/rt `tgcard` | MPS's Winograd shape: a `void` threadgroup pointer read as float and float2 or as half and half2 by helpers chosen at run time (the translator's raw case) or only as half (its typed case), dispatched with 4096 bytes | 1e-5 against the CPU; the two roads' outputs byte for byte; the threadgroup-memory variants on the road (driver.log), on the SPIR-V road with 3.0.49's pair |
| tools/air-nir/rt `reflect` | 24 of MPS's reductions among the 57 made without constants, each pipeline's bindings (name, type, index, access, used) | equal to the SPIR-V road's (the translator's), 26 functions reflected by the translator, none lost |
| r_k24a | a `[[front_facing]]` fragment reading a structure of two fixed arrays at an index from data: kept by the frontend (debt), not by the translator; no SPIR-V made; the same bytes on both roads; the NVK before asks the translator's module | 1e-6 |
| r_k24b | the same through a plain half pointer (a runtime array): kept by both | 1e-6 |
| r_bsearch | round 9's binary search through a bounds-checked buffer: decided by the frontend now (no SPIR-V made); r_kept, r_kept_mixed, r_kept_guarded (stores and 64-bit values in kept buffers) still ask the translator's module | as before |

The full set at the round's last code (the dev plugin and NVK of the last commits, the translator of 3.0.45 to 3.0.49):
220 plugin tests on the road and 219 on the SPIR-V road (this round's `r_k24a` and `r_k24b` added), robust compute 115 of
115 on both, 85 render dumps the same on both roads, the fetch tests in each mode, the WindowServer marker trio,
fetch-direct, shared events, the debug layer and the visible-function tests under it, the ray-query and Winograd cards
(14 and 3, both roads, the same bytes); with no SPIR-V made, `r_k24a`, `r_k24b`, `r_bsearch` and the rounds 16 to 23
kept tests pass and `r_kept`, `r_kept_mixed`, `r_kept_guarded` ask the translator's module (as above). The four fault
counters stayed 0 throughout; WindowServer logged no GPU line.

## The debt by cause, the reflection without the translator's inliner, VFX's vector constant and Winograd's typing (round 25)

Round 25 took Isaac's message of 2026-12-01 20:37Z in its order: classify the debt before the log becomes a list of
tasks, and put the rule that no round raises it without saying why; test the cheaper hypothesis before porting an
inliner; say whether VFX's constant is a specialization or a run-time value; and Winograd without lengths, where the
safe default does not apply.

**The debt, classified (Isaac, 2026-12-01 20:37Z: "if they are all one cause it is one fix, not 113").** Each of
round 24's 113 debt functions (115 buffers) was asked again alone with the translator's module written (`kept_facts.py`
replays `buffer_addresses.rs` kept_roots) and the frontend's new debug line saying what its pre-pass called data (the
value `air_pre_data` stopped at). Grouped by the translator's rule that decides "not kept" and the frontend's reason:

| the translator's rule (buffer_addresses.rs) | the frontend's reason | buffers (functions) | who |
|---|---|---|---|
| no index reaches data (data_dependent :33-46, :74) | a helper's parameter | 53 (53) | GL `__main` fragment b0 / vertex b10: `gld.tex_info_get_swizzle(info, 0..3)` indexing a texture's record in the uniform buffer |
| no index reaches data | a helper's parameter and a phi | 16 (16) | GL `__main`, both of the above and below |
| no index reaches data | a phi | 26 (26) | GL helpers' `switch` on a sampler index choosing a texture-info record (`#sample_lightmap`, `#GetReflection`, ...) |
| no index reaches data | an `air.convert` call | 6 (5) | RenderBox's `mask_image`, `mask_color`, `accumulator_mesh_gradient` (`(int)` of a coordinate) |
| no runtime array (:53, holds_runtime_array) | `air.convert`, `air.[fast_]fmax` and a phi, a phi, a load | 12 (12) | `constant T&` references: `variable_blur`, WindowServer's and CoreAnimation's `fixed_frag_*` b7, `primitive_image` b4, VFX's `viewUniforms` b1, `vfx_post_process` b0 |
| no StorageBuffer at the binding | a phi | 2 (1) | `particle_mesh_vert` b3, b13 (unbound once the translator folds its constants) |

Two rules close what the AIR decides exactly in the translator's "not kept" direction (`air_pre_data`):
- **a helper's parameter** is data only where an argument a call passes for it is (`air_pre_param_data`): the
  translator's module splices the helper (the parameter is the argument) or keeps it a function, whose
  `OpFunctionParameter` `data_dependent` never calls data (no instruction of a block defines it, :37). A helper used
  other than called, or that no live call reaches, stays data.
- **an AIR math call the translator lowers to a value instruction** follows its operands (`air_pre_value_intrinsic`):
  `air.convert.*` (conversions.rs, the conversion opcodes) and `air.[fast_|native_]{fmax,fmin,max,min,clamp,floor,
  ceil,round,rint,trunc}` (`glsl_extinst`, GLSL.std.450): no call, load, image or atomic op is left of them (:44).

What stays debt, and why:
- **phis** (42 of the cache's, the rest's): `data_dependent` follows an `OpPhi` to its incoming values (here constants:
  not data), but the relooper demotes every phi of a function whose plan the planner rejects to a Function variable,
  whose load is data. Which it is, is the planner's verdict for the function holding the phi: decidable from the AIR
  (the port's `air_k16_cfg` classes), not ported for GL programs: their named blocks are now read as the planner names
  them (`%<name>`, tir parse_block_label), and the port stops next at "not one ret, or the plan budget",
  "more than 128 blocks", a loop shape or a switch bypass.
- **no runtime array**: the translator's block typing of a `constant T&` (stage_input BufWrap::Direct after the
  emitter's pointee) is ported for device buffers only (round 23's `air_k23_no_rta`).
- **no root**: `particle_mesh_vert`'s two buffers are unbound in the translator's module (its function-constant folding
  drops their uses); the frontend's view of that gate is not ported ("a gated argument whose gate is not known").

### The debt rule (round 25)

The kept-buffer answer is the frontend's own (round 24), with the translator's module as the oracle of the sweeps. Two
numbers come out of every sweep, by direction:

- **bugs**: a buffer the translator keeps as a bounds-checked storage-buffer descriptor and the frontend reads through
  its address. The invariant is 0 on every list; a change that makes one is reverted.
- **debt**: a buffer the frontend keeps and the translator does not (bounds-checked where the SPIR-V road reads through
  the address). It is safe, and it is the one number that can hide a problem while bugs stay 0.

So the debt is never left as a count. `tools/air-nir/sweep.py --reflect --debt-groups GRAMMAR PREV.json` asks each debt
function again alone (`tools/air-nir/debt_groups.py`: the translator's module written, `kept_facts.py` replaying
`buffer_addresses.rs` kept_roots, and the frontend's `NVMTL_AIR_NIR_DEBUG` line saying what its pre-pass called data)
and prints the debt **by group** (the translator's rule that decides "not kept" | the frontend's reason to keep it),
each with its change from the last round's groups (the `OUT.tsv.debt.json` the same list's sweep wrote then), and the
total's change. **No round raises the debt without a written reason in its notes** (docs/notes/air2nir-roundN-progress.md);
the report prints "THE DEBT ROSE" when it does. A group is closed by a rule the frontend decides from the AIR exactly
in the translator's "not kept" direction; a group that needs what the AIR does not carry stays debt, with its reason
written beside it in "What still reads the translator".

**The reflection without the translator's inliner: the experiment first.** Round 24 left 270 functions (the cache's
191, WindowServer's 4, 75 made without constants) taking the translator's reflection, because a buffer passed only to
helpers that do not read it is `Unused` in the translator's where its text inliner splices the helpers and not where it
does not. Before porting an inliner, Isaac's cheaper hypothesis: reflect before any inlining (the buffer's access as
the entry and its helpers actually use it, followed through the calls: `air_rf_dead_param`, a parameter whose every use
is an argument of a defined helper whose parameter is itself unused, 8 calls deep) and diff that against the
translator's, key by key, over every list.

- The hypothesis does not hold: "Unused" matched the translator on 57 functions and differed on 227 (the cache's 203,
  WindowServer's 4, 20 made without constants; the cache's and the plugin form's counts grew by 12 and 2 with the walk
  through more than one call). One key differs, `bindings[].access`: the frontend's `Unused` against the translator's
  `ReadOnly` or `ReadWrite` in the samples read (the attributes' or the metadata's access).
- The delta, read in the translator, is what the inlining removes: `refine_buffer_access_from_entry`
  (reflect/mod.rs:2788-2820) says `Unused` only where the parameter's name occurs nowhere in the entry's text, and the
  only pass before it that splices helpers is `lower_resource_object_fields` (native/mod.rs:157-175): it runs
  `inline_and_forward_object_fields` (inline.rs:2218, `try_inline(san_ll, None)`: every internal helper, by the word
  `internal` or a `@gld.` name, parse_def_header:261-290) only when the text names an `air.texture` or `air.sampler`
  argument and holds `alloca ` and `store ptr`. The 227 are texts that condition leaves alone (MPS's buffer kernels,
  GL programs without pointer stores, WindowServer's blur downsamplers); the 57 are texts it inlines.
- Only that is applied (`air_rf_dead_spliced`): a dead parameter is `Unused` where the inliner runs and every helper on
  the way is internal, and has the attributes' access anywhere else. Diffed again: **284 of 284 equal**, 0 divergences.
  The frontend's reflection replaces the translator's for them (`NVMTL_AIR_NIR_RES_REFLECT_ACCESS` is no longer set);
  it stays set only where the inliner runs and a helper on the way is not internal (try_inline leaves that call, and
  the name, in the entry): not met on any list, so not measured.

**VFX's three: `probe_grid` is a function constant.** `constant int3 probe_grid [[function_constant(5)]]` is a
specialization constant, not a value read at run time: Apple's compiler makes a vector constant an
`@_Z10probe_grid.MTL_FC_INIT_5_Dv3_i` global (section `air.fc_initializer`, `air.function_constants` index 5, `int3`)
that the module's static initializer copies into `@_ZL10probe_grid`, which `vfx_ddgi_border`, `vfx_ddgi_update` and
`vfx_debug_ddgi` read. Made without constants (VFX's `newFunctionWithName:`), a constant the request does not give
reads 0 (round 12, as the translator's specialization leaves it); the static-initializer fold then checked every byte
of the 16-byte global (its ABI size) while the initializer stores 12 (a `vec3`'s), so `probe_grid` was never known and
the three were refused. The fold now checks the value's store size (the translator's Private `vec3` has no padding);
the three translate made without constants (probe_grid (0,0,0), as on the SPIR-V road) and their reflections are the
frontend's. With VFX's constants they took the road already (round 24).

The cache key: a pipeline made with one value is never served for another. The road's shader-cache entries
(`NVMTLAirNir.m` `nvmtl_air_nir_key_t`, "nir1", and `nvmtl_air_nir_function_reflection`, "nrf1") carry `constants`, the
function's `_fc` (every given constant's index and bytes, 12 for an `int3`: `nvmtl_fc_width`), with the AIR's digest,
the entry, the flags, the sizes and this NVK's and LLVM's identity; a threadgroup-memory variant is made from the same
function object, so from the same constants. Card: plugin_run's new `fc_vec_a`, `fc_vec_b` and `fc_vec_none`
(`metal/fc_vec.metal`, an `int3` at index 5 in VFX's form) make the same function with (1,2,3), (40,50,60) and no
constants in one process (the memo and the shader cache shared) and read three different results, each its own value's,
on the road with no SPIR-V made (MUST_ROAD | NO_SPIRV); `fc_kernel_a/b/c` (three sets of scalar constants) as before.
plugin_run hands a 12-byte constant as `MTLDataTypeInt3`.

**Winograd without lengths.** The translator's default length of a `void` threadgroup pointer is its typing of it
(passes/stage_input/mod.rs:1036-1062, `workgroup_array_elements`): raw (`infer_raw_buffer_params`: more than one
non-wrapper type through its roots, or a vector load through a root whose element is one of those types) is
`uint[2048]`, 8192 bytes; otherwise its one pointee, min(512, 32768 / its size) of them. `air_tg_before_passes` reads
the same from the AIR before any pass: the types of the GEPs through the pointer and of the loads through its direct
aliases (its casts, a live helper's parameter it is passed to), with phis of one root followed, and the vector loads,
twice (with and without phis). The diff on MPS's 16 (the scratch translator's typing, `NULLMOTH_SCRATCH_TG_DUMP`):

| typing from the AIR | kernels | the translator's | |
|---|---|---|---|
| raw by the vector-load rule, both walks: 8192 | 8 (`2x2_3x3_{16x16,16x32,32x16,32x32}`, two cache entries each) | raw 8192 | equal |
| raw by the vector-load rule, both walks: 8192 | 2 (`8x8_3x3_32x32_256_half_intermediate`) | `half[512]`, 1024 | **different** |
| the two walks differ (8192 through phis, 2048 without) | 6 (`*_linear`, `8x8_3x3_32x32_256`) | raw 8192 | not decided |

The two that differ load `<4 x half>` and `<2 x half>` through the pointer in the AIR, and the translator's view (its
native IR after its own text normalizations and inlining of all helpers into the entry) has no vector load there; from
the AIR they look like the eight that agree. So the vector-load rule is not decided from the AIR: a type set decided only
where both walks see more than one type (raw) or one type and no vector load. On the 16: 0 decided, 0 different; their
pipelines without lengths stay on the SPIR-V road and every dispatch that sets the length takes the road (round 24).
The tg card's two kernels (helpers reading the pointer as float and float2, or half and half2) are decided raw, 8192,
equal to the translator's (raw, param-connected): their pipelines without lengths take the road now (the card's new
`-nolen` cases dispatch them without `setThreadgroupMemoryLength:`).

Measured with the round's last NVK (logs/r25/*-end.*; `--debt-groups` against round 24's groups, w34/debt):

| list | functions | bugs | debt, functions (buffers): round 24 -> 25 | debt by group now | the translator's reflection taken: 24 -> 25 | reflections different | asking the translator's module |
|---|---|---|---|---|---|---|---|
| the AIR cache | 10,814 | 0 | 97 (97) -> 44 (44) | no data, a phi 42; no runtime array, a phi 2 | 191 -> 0 | 0 | 1 |
| WindowServer's | 211 | 0 | 0 -> 0 | - | 4 -> 0 | 0 | 0 |
| WindowServer's constant variants | 26 | 0 | 3 (3) -> 3 (3) | no runtime array, a phi 3 | 0 | 0 | 0 |
| CoreAnimation's and RenderBox's records | 193 | 0 | 4 (4) -> 2 (2) | no runtime array, a phi 2 | 0 | 0 | 0 |
| the desktop's records | 456 | 0 | 1 (1) -> 1 (1) | no runtime array, a phi 1 (`fixed_frag_lpf_cpf` b7) | 0 | 0 | 0 |
| made without constants (plugin form) | 4,742 | 0 | 8 (10) -> 4 (6) | no root, a phi 2; no runtime array, a phi 2; a load 1; - 1 | 75 -> 0 | 0 | 2 |
| VFX's 13 acceleration-structure kernels (plugin form) | 13 | 0 | 0 | - | 0 | 0 (10 -> 13 reflected) | 0 |
| MPS's 16 Winograd kernels (plugin form) | 16 | 0 | 0 | - | 0 | refused (no length), as in round 24 | 0 |

In all, the debt went from 113 functions (115 buffers) to 54 (56): 59 functions closed by the two rules, none raised.
The cache's refusals are round 24's (4,853), its two crashes the same two files; the cache's equal reflections went from
5,768 to 5,959 and the plugin form's from 4,633 to 4,708 (the 284 that took the translator's).

**What is left of the round's fifth point (not done; what each needs).**
- `custom_mesh_vert` (made without constants): the translator keeps its buffer 5 (and 4) as descriptors, and the
  frontend, given that answer, refuses: a pointer into buffer 5 is used as a value (a select, a phi, a compare, a
  store or a call of it). In the translator's module that pointer is no value any more (kept_roots would mark the root
  bad otherwise): one of its text normalizations or its emitter rewrites it, which one is not read yet. What it needs:
  that rewrite found and copied exactly, before the frontend's own kept decision.
- `textFragment` (and its cache entry `textFragment_watchPreview`): a pointer into a buffer the frontend keeps by its
  own analysis is used as a value; the translator's module is not made ("logical null buffer pointer requires
  explicit lowering"), so there is no oracle; the SPIR-V road makes the pipeline from the module as emitted (round 26
  measured it; "neither road" was wrong). What it needs: the translator's answer for a root whose pointer is a value
  (kept_roots: bad, so not kept) applied by the frontend itself, which reads the buffer through its address there; that
  is a "not kept" the frontend decides without the oracle, so it waited for Isaac (round 26: his answer is the
  experimental mode, development plugins only).
- Own-kept buffers stored to or read as 64-bit values go back to the descriptor retry: the translator's element form
  (64-bit elements, members of mixed widths, a guarded store at the buffer's end) decides what an access at the end
  does; what it needs is that typing (round 23's `air_k23_no_rta` reads the block, not yet its element form).
- Argument buffers indexed with data: the translator keeps an argument buffer's embedded buffers as descriptors where
  an access chain indexes them with data; the frontend has no kept rule for embedded fields yet (they go to the retry).

### Tested (round 25)

| test | what | tolerance |
|---|---|---|
| plugin_run `fc_vec_a`, `fc_vec_b`, `fc_vec_none` | one kernel with an `int3` function constant in VFX's form (`MTL_FC_INIT_`, copied by the static initializer), made with (1,2,3), with (40,50,60) and without constants in one process: three different results, each its own value's; on the road, no SPIR-V made | exact |
| tools/air-nir/rt `tgcard` `-nolen` | the Winograd shape's two kernels (the tg card's helpers reading the `void` pointer as float and float2, or half and half2) dispatched with no `setThreadgroupMemoryLength:`, their pipelines made without lengths: on the road now (8192 bytes, the translator's typing) | 1e-5 against the CPU; the two roads' outputs byte for byte; maxTotalThreadsPerThreadgroup and staticThreadgroupMemoryLength equal |
| tools/air-nir/rt `reflect` | MPSNeuralNetwork's functions among the 57 of round 23 (pooling gradients among them), each pipeline's bindings: the road now takes the frontend's reflection | the 24 both roads make: the SPIR-V road's bindings (name, type, index, access, used) exactly; the two pooling gradients (`MPSCNNPoolingGradient_generic_batch`, `_inStateTex_batch`, which the translator cannot translate) made on the road with the frontend's reflection; "its reflection is the translator's" 0 times (26 in round 24) |
| the sweeps | every list above, the debt by group against round 24's | bugs 0, reflections different 0 |

The full set at the round's last code (NVK at c3beeb66, the dev plugin of round 24's last plugin commit, which this
round does not change; the translator of 3.0.45 to 3.0.49): 223 plugin tests on the road and 222 on the SPIR-V road
(this round's three `fc_vec` added), robust compute 118 of 118 on both, 85 render dumps the same on both roads, the
fetch tests in each mode with the same bytes, the WindowServer marker trio, fetch-direct, shared events, the debug layer
(9 of 9, the visible-function tests under it with 0 incorrect-binding messages), the ray-query cards 14 of 14 on both
roads with the same bytes, the Winograd-shape cards 5 of 5 on both (the two `-nolen` on the road, on the SPIR-V road
with round 24's NVK; max threads 1024 and static threadgroup memory 0 on both roads); with no SPIR-V made, 14 pass and
`r_kept`, `r_kept_mixed`, `r_kept_guarded` ask the translator's module, as in round 24. The four fault counters stayed
0 throughout; WindowServer logged no GPU line. The reflection card's log carries four of NAK's `from_nir.rs:4578`
panic lines on the road, as round 24's run of it did (the same count; not looked into this round).

## An experimental mode for functions without an oracle, and the validation without one (round 26)

Isaac's direction of 2026-12-01 (23:10Z): production keeps today's rules, with the translator as the oracle of every
resource decision, and a development plugin may make, in an experimental mode, a function the translator cannot judge,
validated without it, so that the frontend's independence is not tied to the translator's coverage for ever. A resource
is not a descriptor because its treatment is in doubt: each decision has to follow from the AIR's semantics and Metal's
resource contract. Nothing a release plugin does changes (no package this round).

**What has no oracle.** The kept-buffer oracle is the translator's module after the plugin's address lowering
(`nvmtl_lower_buffer_addresses`): where that lowering refuses the module, the plugin keeps the module as it was (every
buffer a storage-buffer descriptor) and the SPIR-V road's pipeline is that module, so nothing says which buffers the
lowering keeps. Over the AIR cache and the plugin form that is two functions the road refuses: `textFragment` and its
cache entry `textFragment_watchPreview` (SetupAssistantSupportUI's text animation). The lowering errs with "logical
null buffer pointer requires explicit lowering": the fragment points into its grid buffer (2, `segmentGridIndex`) at
`grid[grid[2 + x + y * width]]` when the pixel's cell is inside the grid and at null otherwise (a phi of the pointer and
null), tests it against null in the entry and again in the helpers it is passed to, and reads the cell's list and the
segments it names (buffer 1, `segments`) through it. The frontend keeps both buffers by its own analysis (indexed with
data) and refuses a pointer into a kept buffer used as a value, the first condition it meets. Round 24 wrote that
neither road made the pipeline; it is made, on the SPIR-V road, from the module as the translator emits it (measured
this round: `r_k26_text_release`, the same bytes with 3.0.51's plugin and NVK and with this tree's release build). The
58 other functions of the cache whose lowering errs ask for no kept buffer (nothing indexed with data): production
makes them on the road already, and the translator's reflection, which exists for all of them, is the same.

**The experimental mode** (`NVMTL_AIR_NIR_NO_ORACLE=1`, development plugins only; tier diag in the registry beside
`NVMTL_AIR_NIR_REFL_CHECK`, review 3.2, since the tier dev takes no new row; a release plugin compiles the switch out).
NVK version 15 adds the request flag `NVMTL_AIR_NIR_NO_ORACLE`, which the plugin sets only for a function without an
oracle (no module, or the lowering refused it and the descriptor retry was refused): the frontend keeps no buffer as a
descriptor and asks the translator for none. Every `[[buffer(n)]]` argument, argument buffers too, is read at its
address, table entry n: Metal binds a buffer argument as the buffer's GPU address plus the offset
`setBuffer:offset:atIndex:` gives, and AIR reads it as a pointer in one flat 64-bit space (address space 1 device, 2
constant), where null is 0 and a compare, select or phi of pointers is one of addresses (a descriptor's offset cannot
hold a null pointer: the translator's own error for this function). An index read from memory is not known when the
shader is made; Metal leaves an access outside the bound range undefined, so no rule of its contract asks for the
bounds-checked descriptor production keeps, and read at its address such an access is not checked (as on Metal; past
mapped memory it may fault the GPU). Textures, samplers and threadgroup memory are bound by their metadata as in
production (a texture read or sampled at 32 + n, written at 480 + n, a sampler at 160 + n): no choice there. Every
decision is written with its reason in the result's report (`result.no_oracle`, JSON), which the plugin appends to
`air-nir-no-oracle.jsonl` in its shader-cache folder; the log says "made WITHOUT AN ORACLE ... validation passed". A
check that fails refuses the function in the experimental mode too. Release plugins and development ones without the
switch refuse such a function on the road as 3.0.51 does (the SPIR-V road makes it); cache entries keep the result up
to version 14's size, so their form is 3.0.51's.

**The validation without an oracle** (`NVMTL_AIR_NIR_VALIDATE`, implied by the experimental mode; the NIR is the same
with and without it; `tools/air-nir/no-oracle`):

- a. *Structure*: `nir_validate` after each of the frontend's stages (emit, `nir_lower_goto_ifs`, the helper guard,
  `nir_lower_vars_to_ssa`, `nir_opt_dce`, the GL uniform buffer, final). NVK is built with NDEBUG, which compiles the
  validator out; the tree's `nir_validate.c` is compiled once more at the end of `air_to_nir.c` without NDEBUG, its
  names renamed and its `abort()` turned into a return with the errors. On the unstructured NIR before
  `nir_lower_goto_ifs` the one invariant the frontend does not keep, blocks listed in reverse post-order, is set aside
  and said.
- b. *Memory accesses*: every memory access of the final NIR is held to the AIR instruction that made it: its mode the
  AIR address space's (device and constant global, or storage buffer for a kept one; threadgroup shared; thread
  scratch; module constants constant data), its bit size and components a type that instruction moves, its alignment
  no stronger than the AIR's; a device address must come from a pointer (a table entry an argument declares, a pointer
  loaded from memory, null), no threadgroup or thread offset from a device address; accesses the frontend makes on its
  own (the table, push constants) are classed apart. Accesses through a pointer that may be null are counted, and
  whether each lies under the AIR's own null test.
- c. *Reflection and bindings*: the frontend's reflection against the AIR's metadata read from the text by the tool
  itself (every argument with its index, kind, type, declared size, address space and an access no wider than its
  qualifier, at its binding; constexpr samplers; fragment inputs as varyings; nothing the AIR does not declare), the
  translator's reflection compared where it exists; the descriptors the final NIR reads against
  `nvmtl_air_nir_abi.h`'s bands and the result's masks.
- d. *NAK*: the pipeline NVK makes of the NIR on this card (RTX 5050, GB207, SM 12.0), a SPIR-V stage of the tool's own
  for the other half of a render pipeline. Other SMs cannot be compiled on the Mac: NAK compiles only through NVK's
  device (its compiler made from the card's own device info) after NVK's lowering of the descriptor sets, and the tree
  has no offline compiler.
- e. *Machine code*: NAK's assembly and the NIR NVK hands it, through `VK_KHR_pipeline_executable_properties` (the
  tree's way to read them): global loads, stores and atomics unpredicated (an address) or predicated, constant-bank loads
  (the table), texture instructions, barriers, and 64-bit compares with zero that feed a branch (the null test); checked:
  a device access has the table's constant-bank load, an AIR barrier has its `bar`, an AIR null test of a device pointer
  its compare and branch.
- f. *Execution*: plugin_run's `r_k26` (our own shader of textFragment's shape: a grid, null outside it, the lists and
  segments it names, a helper Apple's compiler does not inline) drawn in the experimental mode on the road and compared
  with the CPU, and `r_k26_text` (the system's `textFragment_watchPreview` itself, from `PLUGIN_RUN_EXTRA_AIR`, with a
  vertex stage of ours) drawn with a grid that makes its two early returns (an empty list, a null pointer), where it
  returns 0. Their twins `r_k26_release` and `r_k26_text_release` draw as a release plugin makes them (the SPIR-V road).

`nocheck` (C) asks the frontend, the translator and NVK; `no_oracle.py` makes the checks and the class: a function made
only in the experimental mode is "no oracle", never counted as agreement, debt or a bug; `--selftest` corrupts a record
once for each check (11 corruptions, each caught). The sweeps print the class (`AIRSWEEP_NO_ORACLE=1`).

**textFragment_watchPreview without an oracle.** Its decisions: buffers 0 (`uniforms`, `TextUniforms`), 1
(`segments`, indexed with data), 2 (`segmentGridIndex`, indexed with data, a pointer into it phi'd with null and
compared), 3 (`neighborGridIndex`, declared, not read by the final NIR) and 4 (`backgroundUniforms`) at their addresses;
textures 0 and 1 sampled images at 32 and 33 (set 1); the constexpr sampler at 160. Checks: a. every stage valid (the
emit stage with one block out of reverse post-order, set aside); b. 202 device accesses held to the AIR, 4 of the
frontend's own (the table), 0 failures, 33 through the pointer that may be null, all 33 under its null test; c. the
reflection as the metadata says, and the same as the translator's on every key; the bindings in their bands; d. NAK
compiles it (6577 instructions, 24 registers, no spill to memory); e. 198 unpredicated global loads (addresses), 20
constant-bank loads, 20 texture instructions, no barrier, the null test a 64-bit compare with zero feeding a branch;
f. `r_k26` and `r_k26_text` pass on the road, their bytes the SPIR-V road's. The same for `textFragment` (the plugin
form).

**Calibration on functions with an oracle** (part 4): the checks in validate mode (the production rules) over 140 of
the cache's functions (100 whose reflection the translator's equals, 40 with buffers kept by the frontend's analysis),
60 of WindowServer's and 60 of the desktop's records. Every check that failed at first was a wrong check, found and
fixed in the checker, none a hidden bug: a kept buffer's deref reaches its descriptor through two casts; the
reflection names a written texture `StorageImage`, a threadgroup argument `ThreadgroupBuffer`, a colour input
`ColorInput`, a storage access `Storage` and a signed component `Sint`; an index a function constant gives is matched by
its parameter; a function node's third operand holds the arguments and a fourth the patch of a post-tessellation vertex
function (reflected `TessellationEvaluation`); a result mask may name a binding whose reads folded away; a kernel is
asked without buffer robustness and a render stage with robustBufferAccess, as the plugin makes them; NAK predicates
loads under branches, so a predicated load says nothing of bounds. After the fixes: 259 functions made (one tile
function refused, as in production), every check passed on every one.

### Tested (round 26)

| test | what | tolerance |
|---|---|---|
| plugin_run `r_k26` | our shader of textFragment's shape (`metal-render/r_k26.metal`): a grid of cells in a device int buffer, the pointer to the pixel's list null outside it (a phi of a pointer and null, tested in the entry and in a helper Apple's compiler does not inline), the lists and the segments they index read through it; with `NVMTL_AIR_NIR_NO_ORACLE=1` on the road, made without an oracle ("made WITHOUT AN ORACLE ... validation passed" in the log) | 1e-6 against the CPU (exact sums and products; null, empty and drawn pixels each occur); the bytes the SPIR-V road's (3.0.51's) |
| plugin_run `r_k26_text` | the system's `textFragment_watchPreview` itself (SetupAssistantSupportUI's library through `PLUGIN_RUN_EXTRA_AIR`, nothing of it in the tree) with our vertex stage, on the road without an oracle, drawn with a grid whose one cell's list is empty and then with none (its pointer null): its two early returns | exact (0 everywhere); the bytes the SPIR-V road's |
| plugin_run `r_k26_release`, `r_k26_text_release` | the same without the switch: the road refuses them, the SPIR-V road makes them from the translator's module as emitted (its lowering refuses it), as 3.0.51 | the CPU's (r_k26) and 0 (r_k26_text); byte for byte the same with 3.0.51's plugin and NVK and with this tree's release build |
| a release plugin with the switch | this tree's plugin built with `-DNVMTL_RELEASE=1` (no "WITHOUT AN ORACLE" string in it), `NVMTL_AIR_NIR_NO_ORACLE=1` set: `r_k26` and `r_k26_text` stay on the SPIR-V road, as with 3.0.51's plugin | the road each took |
| tools/air-nir/no-oracle | `nocheck` + `no_oracle.py` on `textFragment_watchPreview` (the cache), `textFragment` (the plugin form) and `rk26_fs`, in the experimental mode: checks a to e | every check passes |
| `no_oracle.py --selftest` | a passing record corrupted once for each check (an invalid stage, a failed access check, a buffer's access widened, a binding the AIR does not declare, a descriptor moved, bindings outside the ABI's bands or sets, a failed pipeline, the table's constant-bank load and the null test taken out of the machine code) | 11 of 11 caught |
| the calibration | the checks in validate mode (production's rules) on 140 of the cache's functions (100 equal reflections, 40 with buffers the frontend keeps), 60 of WindowServer's and 60 of the desktop's records | every check passes on all 259 made (one tile function refused, as in production) |
| the sweeps | every list, the debt by group against round 25's, and the "no oracle" class (`AIRSWEEP_NO_ORACLE=1`) | bugs 0, reflections different 0, the debt as round 25's; no oracle: the two functions made, every check passed |

The full set at the round's last code (NVK and the development plugin of this round's tree, the translator of 3.0.45 to
3.0.49): 225 plugin tests on the road and 224 on the SPIR-V road (round 25's 223 and 222, with `r_k26_release` and
`r_k26_text_release`; `r_k26` and `r_k26_text` skipped without the switch), and with `NVMTL_AIR_NIR_NO_ORACLE=1` the same
225 except that the four trade places (`r_k26` and `r_k26_text` pass on the road, their twins skipped): nothing else
moves. Robust compute 118 of 118 on both roads, 87 render dumps the same on both roads (the two new twins among them),
the fetch tests in each mode with the same bytes, the WindowServer marker trio, fetch-direct, shared events, the debug
layer (9 of 9, the visible-function tests under it with 0 incorrect-binding messages), the ray-query cards 14 of 14 on
both roads with the same bytes, the Winograd-shape cards 5 of 5 on both, the reflection card's road bindings the same
as round 25's (23 functions equal to the SPIR-V road's and one split by NAK's panic line, as round 25 joined it); with no
SPIR-V made 14 pass and `r_kept`, `r_kept_mixed`, `r_kept_guarded` ask the translator's module, as before. Host tests:
test_air_nir_plugin 88 ok, the refusal reasons 5 arms, the switch registry 0 problems. The four fault counters stayed 0
throughout; WindowServer logged no GPU line.
The sweeps (logs/r26/*-end.*, with `AIRSWEEP_NO_ORACLE=1`): the cache 10,814 functions, equal 5,959, refused 4,853,
crash 2 (round 25's two); WindowServer's 211, equal 195; its constant variants 26 equal; CoreAnimation's 193 equal; the
desktop's 456 equal; the plugin form 4,742, equal 4,708, refused 20 (14 not reflected, as round 25). Bugs 0 and
reflections different 0 on every list; the debt by group the same as round 25's (cache 44, WindowServer's constants 3,
CoreAnimation 2, desktop 1, plugin form 6 buffers). The "no oracle" class: `textFragment_watchPreview` in the cache and
`textFragment` in the plugin form, each made without an oracle with every check passed; still refused in the
production count, where they belong.

## The intersector's cull parameters, Winograd without lengths, the static initializer's vectors and gates, the debt's phis (round 28)

Isaac's order (2026-12-01 17:59Z): what breaks first, then what covers, then what cleans; no package. The installed
3.0.52 passes MetalAbyss's two tests on the road (part 0, docs/notes/air2nir-round28-progress.md).

**The cull parameters.** An `air.intersect.<tags>` call carries, after the ray, the structure, the mask (with
instancing) and the table (or a function buffer's address, size and stride, then its user data), the payload's pointer
and size, an `i32 0`, then the triangle cull mode, the geometry cull mode, the opacity cull mode and the forced opacity;
accept-any is last (two `i32`s follow it with a function buffer). Measured from Apple's compiler on intersectors that
read every option from a buffer, for every family it takes with one level or none (triangle, curve, world-space data,
extended limits, motion, function buffers with and without user data): the four start at the table's index plus 4,
plus 2 with a function buffer, plus 1 with user data (`meta/intersections.rs` `cull_mode_argument_index`,
`accept_any_argument_index`; the frontend's `air_rt_cull_index`, `air_rt_any_index`). Both roads read them at
`n - 10 .. n - 7`, single-level instancing's places: one argument early for a primitive structure, so its triangle cull
mode was the `i32 0`, its geometry cull mode the triangle cull mode, its opacity cull mode the geometry's and its forced
opacity the opacity cull mode. An intersection query (`air.reset_intersection_query.<tags>`: the query, the ray, the
structure, the mask only with instancing, an `i32 0`, the four, accept-any last) had it the other way in the translator
(the frontend refuses query objects): a primitive structure's query took its mask from that `i32 0` (no instance passes
mask 0: no hit at all) and the four one argument late. The translator's `reset_layout` reads the mask only with
instancing (255 otherwise).

**MPS's Winograd kernels without lengths.** A pipeline made before its dispatch has no threadgroup lengths; the
translator gives a `void` threadgroup pointer its default type. What decides it is the text the translator types, which
the scratch translator's dumps show (w38/wino): made without constants, `nvmtl_translate_fc` leaves the AIR as it is
(`fc_air_specialize.rs:21-23`), so all four helper variants an FC picks among are inlined and seen (float and half
accesses: raw, `uint[2048]`, 8192 bytes); and `vec_scalar_merge.rs` runs before raw-buffer inference: where a phi merges
an element pointer with a pointer to a vector of the same element (a mismatch) and every mismatch of the body has one
element, the component's vector GEPs, loads and stores become that element's, so the two `half_intermediate` kernels
(every variant's pointer `half`) have no vector access left: `half[512]`, 1024 bytes. The frontend now walks the
unfolded AIR without constants and ports that merge (`air_vsm_build`: classify, merge_arms, unify_mismatch_elem; the
walk re-run with the rewrite): 16 of 16 equal to the translator's workgroup size (its module's `Workgroup` variable),
on the road. By Metal's semantics neither number is the kernel's extent: its accesses reach 19,186 bytes
(`half_intermediate`) and 9,444 bytes (`16x16_128`) in constant offsets alone (NAK's shared-memory offsets in the
no-oracle tool's assembly agree with the AIR's), so the length is the dispatch's `setThreadgroupMemoryLength:`, whose
threadgroup-memory variant took the road already; the pipeline without lengths is now the same pipeline on both roads.

**The static initializer.** MPSPermute3 (made without constants) builds `transposePair0` with `insertelement <2 x i8>
<i8 0, i8 poison>, %v, 1` and a select: the frontend's evaluator did not know a vector built on a poison lane (its other
lanes known) and refused the kernel. With it, the SPIR-V road's own failure on the same shape showed: the translator's
`eval_static_rhs` split a select at every comma, so `select i1 %c, <2 x i8> <i8 1, i8 2>, ...` read its chosen arm as the
integer 1 and the emitter refused the vector global (with the constant that picks that pair). Split outside brackets
now (`split_top_level_operands`; the frontend's port `air_tx_piece_top`). VideoToolbox's 14 transfer-session functions
made without constants: their texture and buffer gates come from a static initializer with a `switch`; the frontend
read the translator's value of such a gate only from a specialized text (`air_tx_gate` needs requested constants) and
gave no reflection; without constants the translator's reflection reads the AIR unspecialized, which
`air_tx_gate_unspecialized` already ported for gated buffers' roles. 14 of 14 reflections equal.

**The debt.** A phi in a buffer's index was data to the frontend wherever it stood; the translator's `data_dependent`
(wrapper/src/buffer_addresses.rs:33-46) follows an OpPhi to its values, with a seen set per access chain (:73), so a phi
of constants (a GL program's texture record chosen by a switch) is no data, unless its function's plan is one the
planner rejects: the relooper then demotes every phi of the function to a Function variable, whose load is data. The
frontend now follows a phi where the planner port proves its function's plan admitted (`air_pre_planned`, the port's
`air_k16_cfg` with its state left as it was) and calls it data elsewhere. The cache's phi group 42 -> 22 buffers, bugs 0
on every list; the 22 left are phis in functions where the port stops at a switch bypass merge
(`normalize_switch_bypass_merges`) or at "not one ret, or the plan budget". (Unguarded, the rule measured bugs 0 and the
cache's debt 2, but it is not exact: it would read through its address a buffer of a function whose plan the planner
rejects.) The block typing of a `constant T&` is read as a device buffer's (`air_k23_no_rta`: stage_input's typing reads no
address space, a threadgroup buffer apart): it closes nothing alone, the pointee walk stopping at loads of vectors and
structures; that group stays 12, and the two unbound buffers 2. The debt: 56 -> 36 buffers, 54 -> 34 functions.

### Tested (round 28)

| test | what | tolerance |
|---|---|---|
| translator unit tests | `cull_parameters_follow_each_familys_layout` (13 families' argument counts, cull and accept-any places as Apple's compiler lays them out), `round28_cull_tests` (the intersect call's four parameters and accept-any per family, the query reset's mask and parameters), `a_select_of_a_vector_literal_is_not_its_first_lane` | exact; the suite otherwise as 3.0.52's tree (2,556 pass; the same 24 fixture-count failures) |
| rt cards (`tools/air-nir/rt`) | a primitive structure (`rt_prim`) and an instanced one (`rt_trace`) with triangle cull back and front, forced opaque and non-opaque, opacity cull, geometry cull; intersection queries over both (`rq_prim`, `rq_inst`) | each case's hits equal to the CPU's; the bytes the same on both roads (41 outputs); on 3.0.52's tree 9 cases fail on both roads |
| tg cards `k28-fcsel(-nolen)`, `k28-merge(-nolen)` | a function constant picking a float or a half helper of a `void` threadgroup pointer; a loop's phi merging an element pointer and a pair pointer; the pipelines without lengths must take the road | the CPU's, 1e-4; the same bytes on both roads; on 3.0.52's tree the two `-nolen` take the SPIR-V road (fail) |
| plugin_run `r_k28_pair_a`, `_b`, `_none` | MPSPermute3's shape: a `uchar2` its static initializer builds from a function constant, made with two values and without | exact; on 3.0.52's tree `_b` and `_none` take the SPIR-V road and `_a` has no pipeline on it |
| plugin_run `r_k28_gate_none` | VideoToolbox's shape: a texture's slot and gate from function constants through a switch, made without constants, no SPIR-V made | exact; on 3.0.52's tree the translator ran |
| Winograd oracle diff | the 16 kernels made without constants: the frontend's length against the translator's module's `Workgroup` variable | 16 of 16 equal |
| the sweeps | every list, the debt by group against round 27's, the "no oracle" class | bugs 0, reflections different 0; the plugin form 4,740 equal, 2 refused |

The full set at the round's code (this tree's NVK and translator, the development plugin of 3.0.52, whose source this
round does not change): 229 plugin tests on the road and 228 on the SPIR-V road (round 27's 225 and 224 with the four
`r_k28_*`), the experimental switch 229 as round 27's trade, robust compute 122 of 122 on both, 87 render dumps the
same on both roads, the fetch tests in each mode with the same bytes, the WindowServer marker trio, fetch-direct, shared
events, the debug layer (9 of 9, the visible-function tests under it with 0 incorrect-binding messages), with no SPIR-V
made 15 pass and `r_kept`, `r_kept_mixed`, `r_kept_guarded` ask the translator's module as before, mipmaps, the rt cards
41 of 41 and the tg cards 9 of 9 on both roads with the same bytes, the reflection card's road bindings round 27's. The
no-oracle calibration (validate mode, this round's translator): 259 made of 260, every check passed (one tile function
refused as in production). Host tests: test_air_nir_plugin 88 ok, the refusal reasons 5 arms, the switch registry 0
problems. The four fault counters stayed 0 throughout; WindowServer logged no GPU line.
The sweeps (logs/r28/*-p3b.*): the cache 10,814, equal 5,959, refused 4,853, crash 2 (as round 27); WindowServer's 211:
195 equal in the sweep's form without function-constant values, 211 in the plugin's (a new list); its constant variants
26, CoreAnimation's 193 and the desktop's 456 equal; the plugin form 4,742: equal 4,740, refused 2. Debt by group:
phis 42 -> 22, constant `T&` typing 12 -> 12, unbound 2 -> 2 (56 -> 36 buffers); the new list 3 (measured before the
round too). No oracle: the same two functions, every check passed.

## Independence from the translator, measured; intersection queries, a fragment's primitive id and a kept buffer's null test on the road (round 29)

Isaac's words (2026-12-02): AIR to NIR ships complete when its independence from the AIR-to-SPIR-V translator goes from
85 % to 100 %. This round measures it first, then closes what the measure found, in his order (what breaks, what covers,
what cleans); no package.

**The measure.** `NVMTL_AIR_NIR_NO_TRANSLATOR=1` (tier diag, development plugins only: a release plugin compiles it out)
blocks every entry into the translator a function can cause and says, once per function and entry, which one and why:
making its SPIR-V on any path (at `newFunctionWithName:`, for a pipeline on the SPIR-V road, a sampler, A8, amplified,
threadgroup-memory or stage-in variant, a linked or a lowered stage, the cache entries of all of them), the road's
descriptor retry, the translator's reflection, its links of visible functions, tables and dynamic-library externs, its
tile rewrite, its mesh lowering and the address lowering of a module (`plugin/nvmtl_no_translator.h`; log lines
`NO-TRANSLATOR<TAB>entry<TAB>stage<TAB>function<TAB>why`, and `NTX-FUNCTION` for every function made, both past the log's
repeat limiter). A blocked entry fails as the translator's refusal would. The translator's library is still opened once
per process: its build names the cache tag of the SPIR-V, NIR and library-index entries and the library index requires
it (said once as the entry `load`, not a function's). Sweeps run the same question without the translator ever opened
(`airsweep`'s `AIRSWEEP_NO_TRANSLATOR=1`: the first request's answer decides the entry, and a function that names
visible functions is set apart, the plugin making it at its pipeline's link); `tools/air-nir/independence.py` counts a
log or a sweep. MetalAbyss runs as a normal process with the development plugin loaded into it (a copy whose
`METALABYSS_PLUGIN` loads the plugin as `plugin_run` does; nothing installed).

The independence, before the round's changes (round 28's code) and after (logs/r29/ntx-*, w39/ntx-*, w39/abyss-runs):

| set | functions | no translator call, before | after | what still needs it after, by entry |
|---|---|---|---|---|
| the plugin set (plugin_run's 241 tests, road on) | 279 | 266 (95.34 %) | 270 (96.77 %) | made at `newFunctionWithName:` with the translator 9: four refused by both roads by design (`ib_refuse`, `mad_sat_v`, `tex_pixborder`, `tex_depth_asize`), two without an oracle (`rk26_fs`, `textFragment_watchPreview`: the translator is asked only to find it has no lowered module), three kept buffers in doubt read as 64-bit values or stored to (`r_kept*`) |
| the rt cards (queries among them) | 7, then 8 | 5 (71.43 %) | 8 (100 %) | - |
| the tg cards | 4 | 4 (100 %) | 4 (100 %) | - |
| MetalAbyss: tests, micro, compile, scene light | 85 | 85 (100 %) | 85 (100 %) | - (63 pass, 0 fail, 2 features not advertised) |
| the AIR cache, the plugin's form (made without constants) | 10,800 | 10,797 (99.97 %) | 10,797 of 10,799 (99.98 %) | the descriptor retry 2: `textFragment`, `textFragment_watchPreview` (no oracle); 13 deferred to a link and the 60 s alarm's MPS modules not counted |
| WindowServer, the plugin's form | 211 | 211 | 211 | - |
| WindowServer's constant variants | 26 | 26 | 26 | - |
| CoreAnimation's records | 192 | 192 | 192 | - |
| the desktop's records | 456 | 456 | 456 | - |
| made without constants (the plugin-form list, inside the cache) | 4,742 | 4,740 | 4,741 | the descriptor retry 1: `textFragment` |
| every set (the last inside the cache) | 12,060 | 12,042 (99.85 %) | 12,049 (99.91 %) | |

Every process still opens the translator's library: its build names the cache tag of the SPIR-V, NIR and
library-index entries, and the library index requires it.

**What broke, and is fixed.**
- *The translator's A8-target variant before the road.* For a pipeline with an A8Unorm attachment the plugin made the
  translator's variant of the fragment stage first and only then asked the road, which writes A8 targets itself (round
  13): every A8 pipeline the road took had asked the translator. The variant is now made on the SPIR-V road's path only.
- *A pointer into a kept buffer tested against null* (CoreAnimation/VFX's `custom_mesh_vert`: `if (colors)` of an
  optional `[[buffer(5)]]`). The translator's emitter folds an entry parameter's null test to false (every pointer
  parameter of an entry is not null), so its kept-buffer decision never sees the test; the frontend refused it as a
  pointer used as a value and asked the translator's module, then refused the function. It now tests the buffer's
  address (the table's entry plus the offset) as it tests any pointer the table gives; the test reads no element, so the
  element form the descriptor retry asks for decides nothing. The plugin gives an unbound slot the sink buffer's address
  (never 0), so an unbound buffer is not null on either road.
- *A gate read without constants in the kept-buffer port*: the port read a function-constant gate only from a specialized
  text and stopped at `custom_mesh_vert`'s `[[buffer(14)]]` (its gate from `!is_function_constant_defined(...)`); made
  without constants the translator's meta parse reads the AIR unspecialized, as round 28 found for reflections, and the
  port now does too (`air_k18_gate`). `custom_mesh_vert` is made by the frontend's own analysis: it keeps buffers 1, 4
  and 5 where the translator keeps 4 and 5 (debt: buffer 1, a packed `constant T&` beside an argument buffer the port does
  not cover).

**What covers, now on the road.**
- *Intersection query objects* (`ray_query.rs` `lower_ray_queries`, every arm but `air.intersect.*`, copied as round 24
  copied the intersect arm): allocate (a ray-query variable; the query's every use one of its own calls), reset (round
  28's layout: the mask only with instancing, the four intersection parameters after the `i32 0`, accept-any last; the
  structure an acceleration-structure argument, its user-ID side table at slot 31), next, abort, commit triangle,
  commit bounding box, and every getter the translator carries (types, a candidate's type plus 1, distances,
  barycentrics, primitive, geometry, instance and user instance ids, the SBT offset, front facing, the object-space ray,
  both transforms, the world-space ray and its minimum distance).
- *A fragment's `[[primitive_id]]*: `SYSTEM_VALUE_PRIMITIVE_ID`, flat as the translator decorates its input (NVK's
  `nir_lower_sysvals_to_varyings` keeps the variable's interpolation; a smooth one read 0).

**What cleans.** The constant `T&` typing rule (`air_k23_no_rta`, round 23) now walks whole vector, structure and array
loads of the very type their pointer points at (`ir/pointer_pointees.rs`: the pointee is the GEP's result; a buffer
turns raw only for a load wider than its member) and judges sized and constant buffers too: `variable_blur_frag_lph`,
`variable_blur_frag_lpf` and VFX's `vfx_post_process` are decided as the translator decides them. Left: the 22 phis
(`normalize_switch_bypass_merges`, `native/cfg/blocks.rs:1822-2060`, inserts a block after each bypass predecessor in
the layout order, and the planner port numbers source blocks by layout everywhere after it: its graph has to be
renumbered first), the packed `constant T&` blocks (`debug_color_line_vert`, `custom_mesh_vert`: a GEP of a packed
structure is not ported) and five more `constant T&` buffers the rule does not reach (a first index walked or a use it
does not follow), and the two unbound buffers (`particle_mesh_vert`: the translator's module has no storage buffer at
those bindings; its folding of the helper that reads them is not the folding view's).

**Functions without an oracle in production (a separate commit, so it can be reverted alone; Isaac's choice of
2026-12-02).** Where the descriptor retry finds no lowered module of a function (the translator does not make its module,
or its address lowering refuses it), so nothing says which buffers it keeps, production now makes it on the road with the
experimental mode's decisions (round 26): every `[[buffer]]` read at its address by Metal's contract (null is 0; a
compare, select, phi or store of a pointer is a 64-bit address's), textures and samplers bound from the metadata; and the
checks cheap enough at run time: the access checker (every memory access of the final NIR held to the AIR instruction
that made it) and the bindings the NIR reads held to this ABI (`air_nc_binding_check`: the stage's set at the table,
the GL uniform buffer, a texture 32 + n, a sampler 160 + n, a written texture 480 + n, a kept buffer below 32; the
heap's set; the colour inputs' set); a check that fails refuses it, and the SPIR-V road makes it as before. `nir_validate`
after each stage stays development's: `NVMTL_AIR_NIR_NO_ORACLE` alone no longer implies it, `NVMTL_AIR_NIR_VALIDATE` adds
it, and the development switch `NVMTL_AIR_NIR_NO_ORACLE=1` now asks both and keeps the report
(`air-nir-no-oracle.jsonl`). **What changes in a release plugin:** `textFragment` and `textFragment_watchPreview`
(SetupAssistantSupportUI's text fragment, the only such functions of the cache and the plugin form) were refused by the
road and made by the SPIR-V road from the translator's module as it was (every buffer a bounds-checked descriptor); they
are now made on the road, every buffer at its address, and the system log says once per function "AIR to NIR made ...
without an oracle in <process>". The translator is still asked first (it is how the plugin learns there is no oracle).

### Tested (round 29)

| test | what | tolerance |
|---|---|---|
| the measure (`NVMTL_AIR_NIR_NO_TRANSLATOR=1`, `independence.py`) | the table above, before and after, on every set | the counts; every blocked entry named with its reason |
| plugin_run `r_k29_null`, `r_k29_null_ab` | a vertex function made without constants testing a pointer into a buffer it reads through its descriptor against null, beside a buffer gated by whether a constant is defined (and beside an argument buffer) | 1e-6; on the road, no SPIR-V made; round 28's tree refuses them (the SPIR-V road) |
| plugin_run `r_k29_primid` (`r_primid` on both roads) | a fragment's `[[primitive_id]]` | exact; round 28's tree takes the SPIR-V road |
| plugin_run `r_k29_a8` | `r_a8` with the translator never asked | 1/255; round 28's plugin refuses its A8 pipeline |
| rt cards `r_k29-qprim-cullback`, `r_k29-qinst-mask5`, `r_k29-qmore-all`, `-any`, `-cullback-mask5` | intersection queries that must take the road; `rq_more`: abort, a candidate's distance, the world-space ray, the transforms and the object-space ray, checked in the kernel | the CPU's hits; the same bytes on both roads; round 28's tree takes the SPIR-V road (fail) |
| host `test_no_translator.c` | the switch's values, once per function and entry, the five-field line | 14 arms |
| plugin_run `r_k29_noracle`, `r_k29_text` (and `r_k26_release`, `r_k26_text_release`, which now expect the road) | round 26's function without an oracle and the system's text fragment, made by production (no switch): on the road, every buffer at its address, the run-time checks passed (the log's line) | 1e-6 and exact (0); before the separate commit they take the SPIR-V road (fail); with `NVMTL_AIR_NIR_NO_ORACLE=1` `r_k26` and `r_k26_text` pass with the full validation |
| the sweeps | every list, the debt by group against round 28's, the "no oracle" class | bugs 0, reflections different 0 |

The full set at the round's code (w39/cp, logs/r29/cp-end.log; NVK w39/nvk-6, development plugin w39/plugin-dev-4, the
translator of w38/inst): the plugin set 234 on the road (10 skipped) and 233 on the SPIR-V road (11 skipped; round 28's 229 and 228 with this round's cards), the experimental switch 232, robust compute 122 of 122 on both, 92 render dumps the same on both roads, the fetch tests in each mode with the same bytes, the WindowServer marker trio, fetch-direct, shared events, the debug layer (9 of 9, the visible-function tests under it with 0 incorrect-binding messages), with no SPIR-V made 20 pass and `r_kept`, `r_kept_mixed`, `r_kept_guarded` ask the translator's module as before, mipmaps, `r_k29_a8` and `r_a8` with the translator never asked, the rt cards 46 of 46 and the tg cards 9 of 9 on both roads with the same bytes, the reflection card as round 28's (0 the translator's). The no-oracle calibration (validate mode): 259 made of 260, every check passed (the one tile function refused as in production). Host tests: test_air_nir_plugin 88 ok, the refusal reasons 5 arms, the switch registry's selftest and check (0 problems), test_no_translator 14 ok. The four fault counters stayed 0 throughout; WindowServer logged no GPU line.
The sweeps (logs/r29/*-end.*): the cache 10,814 as round 28 (equal 5,959, refused 4,853 in the sweep's form without constants; the same two MPS modules past the 60 s alarm); WindowServer's 211: 195 equal in that form, 211 in the plugin's; its constant variants 26, CoreAnimation's 193 and the desktop's 456 equal; the plugin form 4,742: equal 4,741 (`custom_mesh_vert` among them), refused 1 (`textFragment`, the "no oracle" class: made without an oracle, every check passed). Bugs 0 and reflections different 0 on every list. The debt by group: phis 22 -> 22, constant `T&` typing 12 -> 10 (`variable_blur_frag_lph`, `variable_blur_frag_lpf` and `vfx_post_process` closed; `custom_mesh_vert`'s buffer 1 added, with its reason: a function that asked the translator's module and was refused is now decided by the frontend's own analysis, and that buffer is a packed `constant T&` beside an argument buffer the port does not cover), unbound 2 -> 2: 36 -> 34 buffers, 34 -> 32 functions; WindowServer's plugin form 3 as in round 28.

## No doubt left to ask, a road without the translator's library, and what cleans (round 30)

Isaac's words (2026-12-02): AIR to NIR ships complete when its independence from the AIR-to-SPIR-V translator reaches
100 %. Round 29 measured 99.91 %; what still needed the translator was the road's descriptor retry (where the
frontend's own kept-buffer analysis was in doubt it asked the translator's module) and, in every process, the
translator's library (it named the cache tag of the road's entries and of the library index). His principle (2026-12-01):
an ambiguous resource is not a descriptor by default; the decision rests on the AIR's semantics and Metal's resource
contract. This round decides every doubt in the frontend, opens the translator's library only for the SPIR-V road, and
packages rounds 28 to 30 as 3.0.53.

**No doubt left to ask (NVK's ABI 16).** With `NVMTL_AIR_NIR2_OWN_DOUBTS` (a second flags word, `request.flags2`) the
frontend decides what the descriptor retry asked the translator's module. A buffer it keeps by its own analysis (round
24: indexed with data, kept bounds-checked unless a ported rule proves the translator does not keep it) is in doubt only
in what an access at its end does: the translator's element form (64-bit elements, a word array that reads a 64-bit value
as two words, members of mixed widths, a raw form that guards its stores) is its own typing of the AIR, and Metal has
none (a buffer is its address and its length in bytes; an access outside it is undefined). So:
- *A kept buffer read as 64-bit values or stored to*: kept, in the frontend's own element form, chosen from the accesses
  themselves: each read and written as itself at its own width, bounds-checked whole (a 64-bit value one access; a vector
  of 32-bit components checked component by component, as every access aligned to 4 is); a store at an offset that an
  index wider than 32 bits makes is guarded against offsets past 4 GiB as the raw form guards it (the descriptor's 32-bit
  offset would land it inside the buffer); such a buffer read with 64-bit accesses is bound only at offsets that are
  multiples of 8 (`result.descriptor_kept8`, the pipeline's `kept8`). `result.descriptor_own` names them; the plugin's
  log gives the form and its reason. In range, every form reads and writes the same bytes; at a straddling element they
  may differ (the sweeps' class `FORM`, never debt or a bug). `r_kept`, `r_kept_mixed` and `r_kept_guarded` (the
  translator's three forms at the buffer's end) pass on the road this way, the translator never asked.
- *A pointer into a kept buffer used as a value* (a phi with null, a compare, a store or a call of it): an address, which
  a storage-buffer descriptor does not have. The frontend refuses with `NVMTL_AIR_NIR_RES_ADDRESSES` and the plugin asks
  again with every buffer read at its address by Metal's contract (round 26's decisions, with production's run-time
  checks): `textFragment`'s class goes straight there, at `newFunctionWithName:` (its reflection) and at its pipeline,
  without the translator asked first. Its reflection is now the frontend's: equal to the translator's.
- *A pointer chosen between two kept buffers* (a select of two buffers' pointers, an if and an else each indexing its own
  buffer): the translator keeps both and joins its storage buffers' pointers; the frontend now does the same (the
  descriptor chosen with the offset, `air_val.ddesc`), where the first cut of this round read them at their addresses and
  the oracle said so (the bug's direction on the card below).
- *An array of argument buffers indexed with data*: the frontend's candidates missed it (it read the argument buffer at
  its address where the translator keeps it: the sweep's `UNASKED`, met on no real set); it is now counted and kept by
  the same analysis, its pointers 64-bit values in the frontend's own form.
With a version-16 NVK the plugin never runs the descriptor retry: no function on the road asks the translator.

**A process on the road without the translator's library.** The road's entries (the frontend's NIR, `nir1`; its
reflection, `nrf1`) are named by the road's own tag, `road-<sha256>`: this plugin's build (its image UUID), NVK's, LLVM's
(the air-runtime the frontend reads AIR with) and the frontend's ABI version, with the modes a tag carries
(`nvmtl_road_tag_set`, `nvmtl_cache_tag_modes`); the library index's records by `idx-<sha256>` (the plugin's build and
the AIR decoders', the air-runtime's LLVM and `nvmtl-air-dis`), and `nvmtl_index_metallib` no longer requires the
translator. Two gates opened it as a side effect: the address table's form (`nvmtl_table_ubo` asked whether the
translator exports `nvmtl_lower_buffer_addresses_ex`, which every translator this plugin ships with does; a module that
still declares a storage-buffer table is moved or refused, as before) and the GL uniform-buffer promotion's gate (it
required the translator's `nvmtl_promote_gl_uniform` at the set layout's creation; the SPIR-V road's promotion now opens
the translator when it is made, the road's is the frontend's). Pretranslation (a game's default) is off on the road: a
function the road makes needs no SPIR-V. The translator's library is opened lazily, the first time the SPIR-V road (or
the translator's reflection, link or lowering) is really asked for, and the log names the place that asked; only the
library beside the plugin is opened (the shared folder's only for the installed bundle), and a bundle without it says
once, plainly, that the SPIR-V road is unavailable in the process (every function the road does not make, and every
function with the road off, is refused). The stale-entry sweep runs per kind: the road's entries of another road build,
the translator's of another translator build (named by the translator's file, read in the background, in a process that
never opens it). **The first start after the install is cold** (the new tags name no older entry).

**What cleans.** The `constant T&` block typing takes packed structures (their members at their packed offsets):
`debug_color_line_vert` is decided as the translator decides it. `normalize_switch_bypass_merges`
(`native/cfg/blocks.rs:1822-2060`) is ported as far as it decides whether it rewrites anything (an intermediate and a
merge of a switch, the bypass predecessors, the merge's phis taking the intermediate's phis): until round 29 the port
refused every function with such an intermediate and merge; where the translator rewrites nothing the planner's graph is
the same, and the 13 functions that stopped there now stop at the next construct not ported (a loop with two latches);
an actual rewrite (each bypass predecessor's edge through a block of its own in layout, which the port's layout
numbering would have to make room for) stays refused, and none is met. The other 9 phi buffers stop at "not one ret, or
the plan budget". The two unbound buffers (`particle_mesh_vert` b3/b13) are not closed.

The independence, before this round (round 29's end) and after (`NVMTL_AIR_NIR_NO_TRANSLATOR=1`, which since this round
also keeps the translator's library closed: each place that asks for it is logged; logs/r30/ntx-*, w40/ntx-after2,
w40/abyss-runs/ntx-after):

| set | functions | no translator call, before (round 29's end) | after | what still needs it after |
|---|---|---|---|---|
| the plugin set (plugin_run's tests, road on) | 279, then 284 | 270 (96.77 %; 270 of 275, 98.18 %, without the 4 refused by design) | 280 of 280 (100 %) and the 4 refused by both roads by design | - (round 29: the descriptor retry of `rk26_fs` and `textFragment_watchPreview`, asked to find no oracle, and of `rk_fs`, `rkm_fs`, `rkg_fs`, a kept buffer in doubt) |
| the rt cards | 8 | 8 (100 %) | 8 (100 %) | - |
| the tg cards | 4 | 4 (100 %) | 4 (100 %) | - |
| MetalAbyss: tests, micro, compile, scene light | 85 | 85 (100 %) | 85 (100 %) | - (63 pass, 0 fail, 2 features not advertised) |
| the AIR cache, the plugin's form (made without constants) | 10,799 | 10,797 (99.98 %) | 10,799 (100 %) | - (round 29: `textFragment`, `textFragment_watchPreview`); 13 deferred to a link and the 60 s alarm's two MPS modules not counted, as in round 29 |
| WindowServer, the plugin's form | 211 | 211 | 211 | - |
| WindowServer's constant variants | 26 | 26 | 26 | - |
| CoreAnimation's records | 192 | 192 | 192 | - |
| the desktop's records | 456 | 456 | 456 | - |
| made without constants (the plugin-form list, inside the cache) | 4,742 | 4,741 | 4,742 (100 %) | - (round 29: `textFragment`) |
| every set (the last inside the cache) | 12,060, then 12,065 | 12,049 (99.91 %; 12,049 of 12,056, 99.94 %, without the 4 refused by design) | 12,061 of 12,061 (100 %) without the 4 refused by design (12,061 of 12,065, 99.97 %, with them) | |
| process-wide: the translator's library opened | every process | yes (its build named the cache tag of the SPIR-V, NIR and library-index entries; the index required it) | no: never on the road (plugin_run: "translator library: not loaded"; MetalAbyss: no open; the sweeps never open it); only the 4 refused by design ask for it, for the SPIR-V road | |

Shapes both roads refuse by design (`ib_refuse`, `mad_sat_v`, `tex_pixborder`, `tex_depth_asize`: the SPIR-V road
refuses them too) are listed apart and not counted.

### Tested (round 30)

| test | what | tolerance |
|---|---|---|
| plugin_run `r_k30_wide`, `r_k30_store` | a ulong table read, and a float and a ulong buffer written, at an index from data (in range and wholly past the end): kept buffers in the frontend's own element form | exact; the same attachment bytes on both roads; round 29's tree asks the translator's module (with `NVMTL_AIR_NIR_NO_TRANSLATOR=1`: no function) |
| plugin_run `r_k30_choice` | a pointer into one of two buffers indexed with data, chosen by an if and an else: both kept, the descriptor chosen | 1e-6; the same bytes on both roads; round 29's tree asks the translator's module |
| plugin_run `r_k30_argbuf` | an array of argument buffers (a pointer and a scale each) indexed with data: kept, its pointer read in the frontend's own form | 1e-6; the same bytes on both roads; round 29's tree read it at its address where the translator keeps it (the sweep's `UNASKED`) |
| plugin_run `r_kept`, `r_kept_mixed`, `r_kept_guarded`; `r_k26_release`, `r_k26_text_release`, `r_k29_noracle`, `r_k29_text` | the translator's three element forms at a buffer's end, and the functions without an oracle, with the translator never asked | exact / 1e-6 as before; on the road, no SPIR-V made, no translator call |
| plugin_run with `PLUGIN_RUN_NO_TRANSLATOR_LIB=1` | the plugin set on the road with a bundle without the translator's library; the same with the road off | on the road every test passes and "translator library: not loaded"; with the road off every function is refused with "the AIR->SPIR-V translator is not loaded" and one plain notice, no crash, the counters unchanged |
| MetalAbyss (w40/abyss-run.sh, `ABYSS_NO_TRANSLATOR_LIB=1`) | its suites with a bundle without the translator's library | 63 pass, 0 fail, 2 features not advertised, as with it; no open attempted |
| the measure (`independence.py`) | the table above on every set; the library's process-wide line | the counts |
| host `test_air_nir_plugin` | a process on the road names its entries and its library index, and picks the table's form, without the translator (with its negative control); the cache key by the road's tag | 90 ok |
| the sweeps | every list, the debt by group against round 29's, the `FORM` and address classes | bugs 0, reflections different 0 |

The full set at the round's code (w40/cp, logs/r30/cp-end.log; NVK w40/nvk-5, development plugin w40/plugin-dev-6, the
translator of w38/inst): the plugin set 238 on the road (10 skipped) and 237 on the SPIR-V road (11 skipped; round 29's
234 and 233 with this round's four cards), the experimental switch 236, robust compute 122 of 122 on both, 96 render
dumps the same on both roads, the fetch tests in each mode with the same bytes, the WindowServer marker trio,
fetch-direct, shared events, the debug layer (9 of 9, the visible-function tests under it with 0 incorrect-binding
messages), with no SPIR-V made 31 of 31 (`r_kept`, `r_kept_mixed`, `r_kept_guarded` and the r_k30 cards among them:
round 29's three asked the translator's module), mipmaps, `r_k29_a8` and `r_a8` with the translator never asked, the
plugin set on the road with a bundle without the translator's library 238 (library not loaded) and the safe start with it
(233 refused plainly, one notice, no crash), MetalAbyss without the library (64 PASS lines, rc 0), the rt cards 46 of 46
and the tg cards 9 of 9 on both roads with the same bytes, the reflection card as round 29's (0 the translator's). The
stale-entry sweep in a road process (w40/stale-test, plugin w40/plugin-dev-7): an entry of another road build and two of
another translator build dropped, the library not loaded. Host tests: test_air_nir_plugin 90 ok, the refusal reasons 5
arms, the switch registry's selftest and check (0 problems), test_no_translator ok. The four fault counters stayed 0
throughout; WindowServer logged no GPU line.
The sweeps (logs/r30/*-end.*, NVK w40/nvk-5): the cache 10,814 as round 29 (equal 5,960, refused 4,852 in the sweep's
form without constants: `textFragment_watchPreview` now made, the address class, its reflection equal to the
translator's; the same two MPS modules past the 60 s alarm; no descriptor retry left, 1 in round 29); WindowServer's
211: 195 equal in that form, 211 in the plugin's; its constant variants 26, CoreAnimation's 193 and the desktop's 456
equal; the plugin form 4,742: equal 4,742 (`textFragment`, the address class, made with every check passed). Bugs 0 and
reflections different 0 on every list; no function of these sets has a buffer in the frontend's own element form (the
`FORM` class is met on the cards only). The debt by group: phis 22 -> 22 (they now stop at a loop with two latches, 13,
and "not one ret, or the plan budget", 9, instead of the switch bypass merge), constant `T&` typing 10 -> 9
(`debug_color_line_vert`), unbound 2 -> 2: 34 -> 33 buffers, 32 -> 31 functions; WindowServer's plugin form 3 as in
round 29.

## The 3.0.53 crash, every call into the translator guarded, and the linked functions without it (round 31)

Isaac installed 3.0.53 and booted (2026-12-02): the boot was clean, but SecurityAgent (at the login window) and an XPC
service of a game crashed with SIGSEGV at 0x0 on one stack: `nvmtl_link_stage` -> `nvmtl_air_nir_lazy` ->
`nvmtl_translator_reflection` -> `nvmtl_reflect_air_cached` -> 0x0. Round 30 opens the translator's library lazily, and
the translator's reflection of a function whose result said its buffer's access was the translator's
(`NVMTL_AIR_NIR_RES_REFLECT_ACCESS`) called `nvmtl_reflect` through a pointer nothing had set yet. The function was a
RenderBox custom fragment linked with an app's effect (SwiftUI's stitchable shaders): a buffer the fragment hands only to
the effect, which does not read it, in a text the translator's text inliner runs on (the effect keeps its layers in a
local object: an `alloca` and a pointer store) but does not splice (the effect is not internal). Round 30's measure missed
it twice: its switch (`NVMTL_AIR_NIR_NO_TRANSLATOR`) refused before that call, and the functions deferred to a link were
not counted. 72c02f0 (from the cloud) opened the library before that reflection. This round reproduces the crash, guards
every call, measures the production path with the linked functions counted, and makes the linked functions independent.

**Reproduced** as a normal process on 3.0.53's tree: the card `r_k31_link` (a fragment handing a byte buffer to a
linked effect that does not read it and keeps its texture in a local array of layers) on a cold cache, the library
present and not yet opened, no switch: SIGSEGV at 0x0, the same stack. RenderBox's own four custom fragments
(`custom_effect_fragment`, `primitive_custom_fragment`, `filter_custom_fragment`, `accumulator_custom_fragment` of the
system's RenderBox library), linked by the plugin's `nvmtl_link_stage` with such an effect (plugin_run's
`PLUGIN_RUN_LINKM`, `tools/air-nir/metal-linkm/lm_rb_layer.metal`): 8 of 8 crash (with and without constants). With
72c02f0, none.

**Every call into the translator guarded.** Each call through one of the translator's function pointers (48 sites, 20
entry points: `xlate`, `_fc`, `_spec`, `_spec_apply`, `_refl`, `_refl_fc`, `_sampler`, `_tglen`, `_stagein`,
`_tile_rewrite`, `_link`, `_link_rt`, `_link_ext`, `_lower`, `_lower_ex`, `_to_uniform`, `_promote_uniform`,
`_lower_mesh2`, `_lower_mesh3`, `_free`; `_vrefs` and `_lower_mesh` are read but never called) goes through a wrapper
(`xl_*`, `NVMTLLibraryLoad.m`) that opens the library, tests the entry point and refuses plainly without them ("the
translator's library is not available in this process (<entry point>)"), the caller's error path as the translator's own
refusal; `nvmtl_xlate_ready` also requires `nvmtl_translate_free`. `tools/check_xlate_guards.py` holds that no other code
calls a pointer and that each wrapper gates its call (it fails on a raw call or a wrapper without its gate; host test).
Three more places were wrong in a cold process: the link of dynamic-library externs tested `xlate_link_ext` before
anything opened the library (a cold process refused every such link), a function's reflection opened the library before
it checked for AIR (iconservicesagent's "(no fragment function)" mapped the translator for nothing), and the
translator's reflection cache key was made before the library was opened ("untagged": the entry was never stored).
Run cold, each test in a process of its own (w41/cold-set.sh), four ways: the road on with the library present (242 pass, 10 skipped; the library opened in the 4 processes of the
shapes refused by design and in no other), the road off with it (241 pass: every SPIR-V path cold, the first call opening
the library: `nvmtl_translate`, `_fc`, `nvmtl_reflect`, `_fc`, `nvmtl_lower_buffer_addresses_ex`, `nvmtl_lower_mesh3`
reached), and both with a bundle copy without the library (the road: 242 pass, the library never loaded; the road off:
237 refused plainly, "the AIR->SPIR-V translator is not loaded"); 0 crashes in 1,008 processes. Of the other 14 entry
points `nvmtl_translate_free` frees every reached call's result; the other 13 are reached by no test of the set (sampler
and threadgroup variants, stage-in, tiles, links, uniform promotion: the road or the C ports take them; specialization
constants: off by default) and are held by the check above.

**The measure, honest.** A development plugin with no switch now says each entry into the translator it actually calls,
once per function and entry ("TRANSLATOR-CALL", attributed by the gate before it), and names the function the library
was first opened for; `independence.py log` counts them. A function counts as independent only if the production path
never opens or calls the translator for it. The linked functions are counted: RenderBox's custom fragments and
`uber_fragment` and MPSImage's `reduce_statistics_intermediate` linked by the plugin with effects of the measure's own
(`metal-linkm`: one that reads nothing, one that keeps its layers in a local object, one that reads everything; with
RenderBox's `_shader_state` constant all ones and without constants), and the AIR cache's 13 functions deferred to a link
linked as the plugin links them (`tools/air-nir/linkset.c`: the plugin's C link and its hint drop, with effects of the
entry's own signature that read nothing, one of them keeping a local pointer) and swept. The table is below.

**What covers.**
- *The reflection of a linked function* is the frontend's: where the translator's text inliner runs and a helper on the
  way is not internal (a linked effect, a visible function table's functions), `try_inline` leaves the call and the
  parameter's name stays in the entry, so the translator reads the attributes' or the metadata's access, as for a used
  parameter; the frontend reads the same. Against the translator's reflection: every linked function compared equal
  (the plugin's check, `NVMTL_AIR_NIR_REFL_CHECK=1`, on the system's libraries: 28 of 28; the cache's linked texts: 26
  of 26). `NVMTL_AIR_NIR_RES_REFLECT_ACCESS` is no longer set: no reflection reads the translator.
- *A texture kept in a local object and read back at a run-time index* (the effects' arrays of layers) was read as an
  argument buffer's handle word: round 15 stores an argument's handle there as a placeholder (0), and a load LLVM's SROA
  did not forward took it for a heap slot (slot 0: a wrong texture, no refusal; `r_k31_link` drew 0 where the SPIR-V road
  drew the texel, before the crash was even reached). The frontend now forwards the handle where one is stored at every
  place the load can read, chooses among textures by the index where they differ (as the translator selects them:
  the lowest index's when the index names no store), and refuses what it cannot place.
- *A linked text's optimization hints*: the link appends each linked module's body with its instruction attachments
  (`!tbaa`, `!noalias`, `!alias.scope`, `!tbaa.struct`, `!range`, `!llvm.loop`, and `llvm.experimental.noalias.scope.decl`
  calls) numbered in its own module; in the linked text they named nodes it does not define (LLVM's parser refused the
  text: the SPIR-V road; an effect built as Metal builds it has them) or other nodes of the entry's. The translator's
  text reader reads no attachment; the plugin now drops them from a linked text before the frontend reads it
  (`nvmtl_link_hints.h`, `tools/test_link_hints.c`).
- *The links themselves* were already the plugin's own, in C (round 20: references and visible function tables, byte for
  byte the translator's text): every link of this round's sets was made by it (none declined). Left to the translator:
  the link of dynamic-library externs (`nvmtl_link_externs`, not ported, met in no set) and a table read by an entry that
  also runs an intersection test (`ift_runtime.rs`, declined by the port); intersection functions themselves are refused
  by the frontend (as by the translator for most of them).
- *What needs information AIR does not carry*: none met. What stays refused by design: an effect that reads a texture
  its entry's constants leave out (made without constants only: RenderBox gives its `_shader_state`; Metal gives no
  binding to such an argument, and the frontend refuses as it refuses any use of an argument a constant removes).

The independence on the production path (no switch, the translator's library present and opened only when something
asks), before this round (3.0.53's behaviour with the measure's hooks: w41/plugin-before, NVK w40/nvk-5) and after:

| set | functions | no translator call, before | after | what still needs it after |
|---|---|---|---|---|
| the plugin set (plugin_run, road on) | 288 | 280 (the 4 refused by design and this round's 4 cards) | 284 (98.61 %; 284 of 284 without the 4 by design) | the 4 shapes both roads refuse by design |
| the rt cards / the tg cards | 8 / 4 | 8 / 4 | 8 / 4 | - |
| MetalAbyss (tests, micro, compile, scene light) | 85 | 85 | 85 (the library never opened) | - (64 pass, 2 features not advertised) |
| the system's libraries linked (RenderBox's 4 custom fragments and `uber_fragment`, MPSImage's `reduce_statistics_intermediate`; 3 and 2 effects, with and without constants) | 32 links | 21 (8 the translator's reflection: 3.0.53 crashes on these 8; 3 the SPIR-V road; the handle-word reads wrong and unseen) | 28 | 4: made without constants, an effect reads a texture its entry's constants leave out (refused by design) |
| ... with RenderBox's constants given | 15 | 11 | 15 (100 %) | - |
| the AIR cache's 13 functions deferred to a link, linked as the plugin links them (2 effects each) | 26 | 17 (9 `REFLECT_ACCESS`) | 26 (100 %) | - |
| the sets of round 30 swept (the cache in the plugin's form 10,799, WindowServer's 211, its constant variants 26, CoreAnimation's 192, the desktop's 456; made without constants 4,742, inside the cache) | 11,684 | 11,684 (round 30's end) | 11,684 (100 %) | - |
| **every set, the linked functions included** | 12,123 (the 4 refused by design apart) | 12,099 (99.80 %) | 12,119 (99.97 %) | the 4 constants-off links above; with RenderBox's constant given, 100 % |

The kept buffers of the linked texts against the translator's module (the cache's 26, RenderBox's constant given):
reflection equal 26 of 26, bugs 0; the frontend keeps more in 8 functions (10 buffers: debt, a new set). Made without
constants two buffers differ in the bug's direction, each the argument of a buffer the constants leave out: the
frontend binds nothing (every read of it is folded away), the translator's constant-less module keeps it once its text
inliner has spliced the helper that reads it; with the constant given both keep the same buffers.

### Tested (round 31)

| test | what | tolerance |
|---|---|---|
| plugin_run `r_k31_link` | a byte buffer handed only to a linked effect that does not read it, the effect's texture in a local array of layers indexed at run time | exact; both roads, the same bytes; 3.0.53's plugin crashes (SIGSEGV at 0x0), round 30's behaviour reads a wrong texture and asks the translator's reflection |
| plugin_run `r_k31_linkmd` | the same effect built as Metal builds it (`!tbaa` in its text) | exact; both roads, the same bytes; before: "use of undefined metadata", the SPIR-V road |
| plugin_run `r_k31_choice` | two textures in a linked effect's local layers, the one at a run-time index sampled | exact; both roads, the same bytes; before: the SPIR-V road (and, with the hints dropped, heap slot 0) |
| plugin_run `k31_vft` | a visible function table whose functions ignore a byte buffer they are handed, one keeping its texture in a local object | exact; both roads; before: a wrong value and the translator's reflection |
| plugin_run `PLUGIN_RUN_LINKM` | the system's RenderBox and MPSImage functions linked by the plugin's `nvmtl_link_stage` (w41/linkm-3.txt), each in its own process | the table above; 3.0.53: 8 crashes |
| w41/cold-set.sh | every plugin test cold, in its own process: the road on and off, with the translator's library and with a bundle without it | 0 crashes in 1,008 processes; the library opened, with the road on, only by the 4 refused by design; without it every SPIR-V function refused plainly |
| `tools/check_xlate_guards.py`, `tools/test_link_hints.c` | no call into the translator without the library opened; a linked text's hints dropped | in test_air_nir_plugin: 94 ok |
| the sweeps | every list, the debt by group against round 30's | bugs 0, reflections different 0, the debt by group as round 30 (33 buffers: the cache 22, WindowServer's constant variants 3, CoreAnimation's 2, the desktop's 1, made without constants 5 and WindowServer's plugin form 3, inside those); the linked texts: reflections equal, bugs 0 with constants |

The full set at the round's code (w41/cp2, logs/r31/cp-end2.log; NVK w41/nvk-6 = 77e12317's frontend, development plugin
w41/plugin-dev-3, the installed 3.0.53 bundle's translator for the SPIR-V road): the plugin set 242 on the road (10
skipped) and 241 on the SPIR-V road (11 skipped), the experimental switch 240, robust compute 123 of 123 on both, 99
render dumps the same on both roads (the r_k31 cards among them), the fetch tests in each mode with the same bytes, the
WindowServer marker trio, fetch-direct, shared events, the debug layer (9 of 9, the visible-function tests under it with
0 incorrect-binding messages), with no SPIR-V made 35 of 35 (the r_k31 cards and `k31_vft` among them), mipmaps,
`r_k29_a8` and `r_a8` with the translator never asked, the plugin set on the road with a bundle without the translator's
library 242 (library not loaded) and the safe start with it (237 refused plainly, one notice, no crash), MetalAbyss
without the library (64 PASS lines) and on the production path (85 of 85 functions with no translator call, the library
never opened), the rt cards 46 of 46 and the tg cards 9 of 9 on both roads with the same bytes, the reflection card (0
the translator's), the system's linked functions (32 processes, 28 with no translator call) and the cold set (1,008
processes, 0 crashes). Host tests: test_air_nir_plugin 94 ok, the refusal reasons 5 arms, the switch registry's selftest
and check (0 problems), test_no_translator and test_link_hints ok. The four fault counters stayed 0 throughout;
WindowServer logged no GPU line. The first end sweep (at 16adef35) refused 30 of MPS's LSTM kernels made without
constants: the handle check counted a buffer pointer stored later in the layout as a possible handle; fixed in 77e12317
(a store not yet made is a placeholder only if it is an argument's or a global's handle), the 30 equal again, and the
end runs above were made again at that code. A kernel that intersects through an intersection function table with a
linked intersection function (`metal-linkm/lm_ift`) still needs the translator: the C link declines it, and the frontend
refuses the linked text (before and after the same).
The debt (item 4 of the brief) was not worked on this round.

## Phases

The sections above are the record, round by round, and each keeps the numbers of its day. This is where the phases
stand now (2026-12-02, the end of round 31).

1. **The frontend and its tests** (rounds 1 and 2): done. `nvk/air/air_to_nir.c` reads compute kernels, vertex,
   fragment and tile functions, with their function constants, and gives their reflection; mesh and object stages
   reach it lowered by the plugin (round 20). Since 3.0.50 it is built at `src/compiler/air` into the Vulkan runtime
   (round 24), outside `src/nouveau`; ray queries on instance acceleration structures are on the road (round 24), on
   primitive ones too, every cull mode and forced opacity read at its family's places (round 28), and intersection
   query objects (round 29).
2. **The plugin asks the road first for every compute pipeline** (round 3): done.
3. **Render pipelines** (round 4): done. What round 4 left on the SPIR-V road for its rewrites of render stages is on
   the road since: framebuffer fetch (round 8; by copies, round 19), tessellation, raster order groups and dual-source
   blending (round 10), GL programs, stencil export and A8 targets (round 13), pipelines without a fragment function
   (round 14), programmable sample positions and multiview (round 19; real multiview behind
   `NVMTL_VERTEX_AMPLIFICATION=1`).
4. **The road as the only translation of what it takes** (round 5): done. `newFunctionWithName:` leaves the translator
   out of every function the frontend translates and reflects; the SPIR-V of a function is made only when something
   asks for it, and the log says which and why (`NullMoth: SPIR-V road in <process>: ...`, round 14). WindowServer
   takes the road since 3.0.24 (round 7).
5. **The translator only as the safe start**: under way. The road is on by default in every process. The ways back:
   `nvairnir=0` in the boot arguments (off everywhere), `NVMTL_AIR_NIR=0` in the settings file, and by themselves the
   per-process fallback after a GPU fault (round 7), the marker a process leaves when it dies making a pipeline
   (round 13) and WindowServer's marker. The translator's AIR-to-AIR steps the road took the output of are ported to
   C in the plugin and held equal to it byte for byte: the tile rewrite (`plugin/nvmtl_tile_rewrite.h`, round 19),
   the visible-function link and its tables (`nvmtl_link_refs.h`, `nvmtl_link_tables.h`) and the mesh lowering
   (`nvmtl_mesh_lower.h`), round 20. Since round 24 kept buffers are the frontend's own answer (below), so the
   descriptor retry is gone where it decides. Since round 29 the independence is measured
   (`NVMTL_AIR_NIR_NO_TRANSLATOR`, development plugins): of 12,060 functions over every set, 12,049 (99.91 %) were made
   with no call into the translator at round 29's end (12,042, 99.85 %, at round 28's end). Since round 30 (3.0.53) no
   function on the road asks it (the frontend decides every doubt itself, NVK's ABI 16) and a process on the road does
   not open its library (the road's cache tag and the library index are the plugin's own): 12,061 of 12,061 functions
   (100 %) over every set, the 4 shapes both roads refuse by design apart; the table is in the round 30 section.
   Round 31 (3.0.54) corrected that measure: it counted neither the functions made at a pipeline's link nor what the
   production path (no switch) calls, and 3.0.53 crashed on a linked RenderBox fragment whose reflection it asked the
   translator for. Every call into the translator is now guarded, the production path is measured (TRANSLATOR-CALL), and
   the linked functions are counted and made without it (the table is in the round 31 section). What is left of this
   phase is the translator's role as the oracle (below) and the safe start.

What still reads the translator, and what neither road takes:

- **What the measure finds** (round 31: the production path with no switch, each call the plugin actually makes said
  once per function, the linked functions counted; round 30: the plugin's own log with every entry blocked and the
  library kept closed, and the sweeps): nothing on the road, linked functions included, but an effect that reads a
  texture its entry's constants leave out when made without constants (refused by design: Metal binds no such
  argument). The translator's library is opened only for the SPIR-V road: the safe start
  (`nvairnir=0`, `NVMTL_AIR_NIR=0`), the GPU-fault fallback and the markers, a function both roads refuse by design
  (`ib_refuse`, `mad_sat_v`, `tex_pixborder`, `tex_depth_asize` in the plugin set; none in the cache, WindowServer's,
  CoreAnimation's or the desktop's sets), and the oracle tools (the sweeps, the cards' SPIR-V road). Until round 29 the
  descriptor retry asked it for a kept buffer in doubt and for a function without an oracle, and every process opened
  its library for the cache tag and the library index.

- **Functions without an oracle** (round 26): a pointer into a buffer the frontend keeps, used as a value (joined with
  null), which the translator cannot lower (its module is not made, so nothing says which buffers it keeps): since round
  29 production makes such a function on the road with the experimental mode's decisions and its run-time checks (the
  access checker, the bindings held to the ABI), and refuses it to the SPIR-V road only when a check fails; since round
  30 it goes there straight (`NVMTL_AIR_NIR_RES_ADDRESSES`: an address, which a descriptor does not have), at
  `newFunctionWithName:` too, and its reflection is the frontend's (equal to the translator's). `textFragment` and
  `textFragment_watchPreview` are the only two in the cache and the plugin form. A development plugin with
  `NVMTL_AIR_NIR_NO_ORACLE=1` makes them by Metal's contract alone, validated without an oracle; every check passes.

- **Kept buffers.** Since round 24 the frontend decides which buffers it keeps as storage-buffer descriptors by its own
  reading of the AIR (Isaac's choice of 2026-12-01): every buffer a render stage indexes with data is kept,
  bounds-checked, unless the rules ported in rounds 16 to 23 prove the translator does not keep it; where those rules
  decide every buffer, the answer is the translator's exactly. Over the AIR cache, WindowServer's functions,
  CoreAnimation's and the desktop's records, no function keeps less than the translator (bugs 0); the frontend keeps
  more (debt) in 22 of the cache's functions, 3 of WindowServer's constant variants, 2 of CoreAnimation's, 1 of the
  desktop's and 4 made without constants (32 at round 29's end; 34 in round 28, 54 in round 27, 113 in round 24). By
  cause: a phi whose incoming values are not data, which the translator keeps an `OpPhi` in a planned function and
  demotes to a Function variable where its relooper runs: since round 28 followed where the planner port proves the plan
  admitted, 22 buffers left where the port stops (a switch bypass merge, past one ret or the plan budget); the block
  typing of a `constant T&` (no runtime array) 10 (round 29: whole vector and structure loads read; a packed structure
  not); two unbound buffers the translator's constant folding drops (34 buffers; 36 in round 28, 56 in round 27). Round
  30: the packed structure of `debug_color_line_vert` typed as the translator types it (33 buffers: phis 22, `constant
  T&` typing 9, unbound 2); the phis stop now at a loop with two latches (13) or past one ret or the plan budget (9).
  Since round 30 the translator's module is never asked (the descriptor retry is gone with a version-16 NVK): a buffer
  so kept that is stored to or read as 64-bit values takes the frontend's own element form (each access as itself,
  bounds-checked whole; the sweeps' `FORM` class where the translator's module types it otherwise: an access straddling
  the buffer's end may differ, nothing else); a pointer chosen between two kept buffers keeps both; an array of argument
  buffers indexed with data is kept; a pointer into a kept buffer used as a value is an address (above). Until round 29
  the retry asked for 1 function of the cache (`textFragment_watchPreview`; 164 in round 24) and 1 made without
  constants (`textFragment`; 37 in round 24).
- **Reflections.** None any more (round 25): a buffer passed only to helpers that do not read it is reflected by the
  frontend as the translator does, `Unused` where the translator's text inliner runs (a texture or sampler argument,
  `alloca ` and `store ptr` in the text) and splices the internal helpers on the way, its attributes' access anywhere
  else. The 284 functions that took the translator's reflection in round 24 (the cache's 191 and 12 more, WindowServer's
  4, 77 made without constants) take the frontend's, equal key by key; no reflection differs on any list. A text the
  inliner runs on where a helper on the way is not internal (a linked effect, a table's functions: met in round 31,
  RenderBox's custom fragments, where 3.0.53 asked the translator and crashed) is the frontend's too since round 31:
  the name stays in the entry, the attributes' or the metadata's access, equal on every linked function measured.
- **Linked functions** (round 31): linked by the plugin in C (round 20), their text's optimization hints dropped (each
  module numbers its own), made and reflected by the frontend. Left to the translator: dynamic-library externs (not
  ported; met in no set), a table read by an entry that also runs an intersection test (declined by the C port), and
  intersection functions (refused by the frontend).
- **MPS's 16 `cnnConvWinograd_*` kernels:** on the road without threadgroup lengths too since round 28, the `void`
  pointer typed as the translator's text types it (unfolded without constants; its vector/scalar pointer merge): 16 of
  16 the translator's length. Neither default holds what the kernels access; their length is the dispatch's.
- **Functions made without constants:** VideoToolbox's 14 transfer-session functions reflected by the frontend and
  MPSPermute3 on the road (round 28). WindowServer's 16 refused in the sweep's request without function-constant values
  are a form the plugin never sends; in its own (made without constants) all 211 are equal.
- **custom_mesh_vert:** made by the frontend's own analysis since round 29 (its pointer into buffer 5 is only tested
  against null, which the translator folds; its buffer 14's gate read unspecialized): buffers 1, 4 and 5 kept where the
  translator keeps 4 and 5 (debt: buffer 1).
- **Acceleration structures:** instance ones on the road since round 24 (NVK's software traversal), primitive ones
  since round 27, their cull modes and forced opacity right since round 28; a structure loaded from memory or an
  argument buffer, `is_committed_triangle_front_facing` (the translator does not carry it), motion, curves (other than
  the intersection's curve data) and intersection functions stay refused, as the translator refuses most of them;
  intersection query objects are on the road since round 29.
- **`fixed_frag_lpf_cpf`** (CoreAnimation): its kept answer is the frontend's own now (buffer 7 kept as well as 8:
  debt, a `constant T&` the translator types without a runtime array, read at an index from a phi); the translator is
  no longer asked for it, and no function of the desktop's records needs SPIR-V.
- **VFX's DDGI kernels made without constants** take the road since round 25 (`probe_grid`, an `int3` function constant
  read as 0 when not given, as the translator reads it).
- **Kept buffers' bounds** (Isaac, 2026-12-01 18:03Z): the check on the base address once at the entry, clamped to the
  buffer's static maximum extent, instead of NVK's check per access through the storage-buffer descriptor: not done
  (the extent needs a range analysis of the index the frontend does not have yet). Next.
- **The translator** stays in the tree, as the test oracle (the sweeps, the cards' SPIR-V road) and the safe start
  (`nvairnir=0`), until the diff is clean on the whole cache and on the functions refused today once they take the
  direct path (Isaac's condition): the debt above (by group: phis 22, constant `T&` typing 9, unbound 2 at round 30's end) is what is left of it; no function on the road asks
  it and no reflection reads it any more. A process on the road does not open its library (round 30).
- **Refused on both roads:** none of the 13 acceleration-structure functions any more. (`unpack_unorm565_to_float`, refused
  on both until round 21, is on both: Apple's own AIR runtimes give its layout.)
