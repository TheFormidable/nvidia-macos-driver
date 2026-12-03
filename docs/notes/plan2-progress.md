# Plan-2 (w32) progress

In-tree copy of w32/progress.md at the end of the round (2026-12-01). A3 stopped: there is no exact wait design from
the ticket, and Mesa's AGENTS.md (in the Mesa clone build_nvk.sh exports) asks AI agents not to change src/nouveau, so
no NVK, NAK or frontend change was made this round; how that work goes on is the owner's decision.

Brief: w32/instructions.txt. Source: src at a1adcb1d (branch claude/project-thread-gxf7qa). caffeinate pid in
w32/caffeinate.pid (started 2026-12-01 ~05:04Z). Counters 0/1/0/1 at the start (plan-1's one fault); 0/2/0/1 since A's w1-wrap probe run (see A).
Running driver: 3.0.45 (kexts and installed bundle). Isaac installed 3.0.48 (w31) at ~05:08Z without restarting: until
the restart the running kernel side is still 3.0.45. Every GPU run below names what it ran on. A restart ends this
session; go on from here.

## C. Shared events between processes: DONE

- w31/c-shared-events/shared-events.patch applied as it was, then made ON by default: nvmtl_shared_event_handles_on()
  is on unless NVMTL_SHARED_EVENT_HANDLES=0 (the escape: every event stays in its process, both handle calls answer
  nil, as 3.0.48). Row in tools/switches.tsv (escape, since 3.0.49, review 3.2), docs/SWITCHES.md regenerated,
  switch_registry.py check 0 problems.
- Test in the tree: tools/metal-events/shared_event_test.m (the default now on; =0 checks the nil answers) and its
  runner tools/metal-events/run_shared_event_test.sh PLUGIN NVK OUTDIR: on-nir (NVMTL_AIR_NIR unset), on-spv
  (NVMTL_AIR_NIR=0), off (=0), nowake (the negative control: the runner builds the same plugin source without the two
  lines of NVMTLEventSync.m that ask -nvmtlWakeWhen:, and expects the child's command buffer never to complete, exit 14).
- Run (w32/sev/run1; dev plugin w32/plugin-dev-c = the tree with C, NVK out/nvk-build = the tree's, running kernel
  3.0.45): on-nir PASS (child GPU signal of 3 seen 1.4 ms after the parent's CPU 2; child buffer filled, completed after
  966 ms = the parent's pause; listeners at 1 and 4 ran with the child's own event), on-spv PASS, off PASS (both nil),
  nowake as expected (parent: 3 NOT seen in 5 s; child: command buffer status 3 = committed after 10 s, exit 14).
  Counters 0/1/0/1 before and after every run.

### Where WindowServer could reach this (only a boot shows it)
- What changes: -[NVMTLSharedEvent newSharedEventHandle] answers a handle (was nil) in every process, WindowServer
  included; -[NVMTLDevice newSharedEventWithHandle:] answers an event over the handle's IOSurfaceSharedEvent (was nil);
  a shared event's value, listeners and CPU waits then live in the kernel event; a command buffer waiting on a shared
  event's value not reached yet asks for a listener that pumps its process (queue "nvmtl.sharedevent.pump").
- An event becomes shared only when a handle is made of it or it is made from a handle. Events of WindowServer's own
  that no one asks a handle of stay exactly as in 3.0.48 (local storage, local pump).
- Paths into WindowServer: (1) an app (ours: a process on this device) makes a handle of its event and sends it to
  WindowServer over XPC/CoreAnimation; Core Animation there opens it with our device's -newSharedEventWithHandle: and
  waits on it in WindowServer's command buffers (before: nil, so whatever CA's fallback is). A WindowServer command
  buffer that waits on an app's value is held until the app signals it (as on Apple's drivers); a crashed app that never
  signals would hold that queue: only a boot shows whether CA does this and how it times out. (2) WindowServer makes a
  handle of one of its events and hands it to an app (before: nil). (3) QuartzCore and SkyLight use IOSurfaceSharedEvent
  directly (QuartzCore imports _OBJC_CLASS_$_IOSurfaceSharedEvent and ...Listener; SkyLight
  _IOSurfaceSharedEventGetMachPort; read with xcrun dyld_info -imports): those fences never pass through the plugin; the
  plugin is reached only if CA wraps such a port in an MTLSharedEventHandle and asks our device for an event (no
  framework of CoreImage, VideoToolbox, AVFoundation, WebKit/WebCore, MetalKit, MediaToolbox, RenderBox,
  ScreenCaptureKit imports MTLSharedEventHandle's class; they reach it through Metal's API). (4) A command buffer of ours
  waiting on Metal's own _MTLSharedEvent (made by -newSharedEventWithMachPort:, _MTLDevice's) has no -nvmtlWakeWhen: and
  is pumped as in 3.0.48 only by this process's own activity (not changed).
- If the desktop hangs or a window stops updating after a boot with 3.0.49: NVMTL_SHARED_EVENT_HANDLES=0 in the
  settings file, as 3.0.48.

## B. Framebuffer fetch read directly (also in WindowServer)

Code (commit b9b65d83, pushed):
- nvmtl_vk.c nvmtl_fetch_direct_on(): on when fetch is off (WindowServer's default, NVMTL_NO_FBFETCH=1 elsewhere) and
  copies are off, unless NVMTL_FETCH_DIRECT=0 (the escape: zeros, as 3.0.48). nvmtl_vk_fetch_texture_active() = copies or
  direct (the road's NVMTL_AIR_NIR_FETCH_COPY flag and fetch_ok in NVMTLAirNir.m read it).
- Pipelines (only those whose fragment reads [[color(n)]]): SPIR-V road rewritten by nvmtl_spirv_fetch_to_texture as
  copies do; the road asked with NVMTL_AIR_NIR_FETCH_COPY (version 13); layout g_fcopyLayout (sampled images at set 3,
  192+n); new nvk_pipeline.fetch_direct = the mask.
- Draw (nvmtl_vk_cmd_bind_set): nvmtl_fdirect_set names c->fetchview[i] in GENERAL where c->fetchok (one sample, one
  layer, no multiview, not a 3D slice, sampled usage), else the dummy image (SHADER_READ_ONLY); one set per pass/mask/views;
  c->fetch_draw = 2; nvmtl_fetch_barrier with dst SHADER_READ when fetch_draw == 2 (NVK: SHADER_SAMPLED_READ ->
  INVALIDATE_TEX_DATA, the same as INPUT_ATTACHMENT_READ). Small triangle lists split by nvmtl_fetch_split (fetch_draw != 0).
- Layout: GENERAL in the descriptor; the pass keeps COLOR_ATTACHMENT_OPTIMAL. NVK offers VK_EXT_attachment_feedback_loop_
  layout (attachmentFeedbackLoopLayout = true) but NVK reads colour layouts nowhere and the colour feedback-loop pipeline
  flag is not read (nvk_shader.c reads only the depth/stencil one); colour compression is transparent to the texture unit.
- Linear + mixed (NVK's hidden tiled shadow): a pass begun BY a reading pipeline gets the tiled stand-ins
  (nvmtl_vk_cmd_begin_pass, condition fbfetch_on || p->fetch_direct); a reading pipeline joining a pass a non-reading one
  began (NVMTLObjects.m nvmtlBindSamplerPipeline: fetch_direct && !active_render_shadows && nvmtl_vk_pass_linear_mixed)
  ends it and begins it again through stand-ins (nvmtlFetchStandIn). Hazard model: fetch_direct treated as fetch_mask
  (not eligible for dynamic rendering; a join forces full).
- Passes and pipelines that do not read: unchanged (no input attachment declared, no usage/layout change).

Card tests (tools/fetch-direct: fd.metal, fetch_direct_test.m, run.sh; dev plugin w32/plugin-dev-b1, tree NVK, translator
w28/inst, running kernel 3.0.45). 10 cases: tiled BGRA8 (fill, read x2 overlapping instances, fill, read), rgba16f,
r16f, r32f, linear (buffer texture, 256-B rows), mixed-own, mixed-join, pathblit (BGRA8+BGRA8+R16F, reads color(2) x3 with
fills between), inplace (void fragment writing color(0) to a texture), noatt (color(1) absent = zeros).
- w32/fd/r1 and r2: direct (NVMTL_NO_FBFETCH=1) 10/10 PASS both roads; zeros (NVMTL_FETCH_DIRECT=0, FD_EXPECT=zeros) every
  case FAILS against the model and matches the zeros model, both roads; fetch on (input attachments) 10/10 both roads.
  Counters 0/1/0/1 throughout.
- Negative control of the join restart (w32/fd/nojoin: the tree without the nvmtlFetchStandIn line): mixed-join FAILS
  on both roads (attachment 0 reads the linear image's stale clear: 32768 values), mixed-own passes.
- Cost (FD_COST=1, GPU ms, median of 5, 512x512 BGRA8; nir / spv):
  | pass of 200 reading draws | direct | zeros (3.0.48) | fetch on (input att.) | copies |
  |---|---|---|---|---|
  | full-target quads | 1.606 / 1.470 | 0.596 / 0.585 | 1.609 / 1.502 | 13.839 / 4.201 |
  | 64x64 quads | 0.989 / 0.872 | 0.041 / 0.027 | 1.005 / 0.886 | 3.808 / 3.826 |
  | mixed linear+tiled, joined after a fill | 3.291 / 2.628 | 1.448 / 1.295 | 2.548 / 2.254 | 110.634 / 111.554 |
  Per draw (each split into 2 triangles, 2 barriers): direct costs 4.4-5.1 us over zeros (about 2.4 us per barrier),
  the same as fetch on's input attachments; copies 19-69 us per draw. Mixed pass: the stand-in restart costs ~1.3 ms
  for 200 reads (one restart + the stand-in copies), the copy alternative 0.55 ms PER reading draw: stand-ins chosen.

- plugin_run's fetch tests (w32/fetchsets.sh -> w32/fs; r_fetch r_fetch_mrt r_fetch_noatt r_rog; render_tests.h
  rfetch_mode now expects the attachments' values with NVMTL_NO_FBFETCH=1, zeros only with NVMTL_FETCH_DIRECT=0):
  on / direct / zeros / copies 4/4 each on both roads; counters unchanged. tools/test_air_nir_plugin.py updated (the
  fetch strings) and ok; test_switch_registry 0 failed; test_graphics_bindings PASS; test_a8_framebuffer_fetch ok.
- WindowServer default: ON (fetch is off there and copies are off unless boot-arg nvfetchcopy=1). Escape
  NVMTL_FETCH_DIRECT=0 in the settings file (row in tools/switches.tsv, escape, since 3.0.49, review 3.2): zeros, as
  3.0.48. Fetch by copies unchanged (nvfetchcopy=1 / NVMTL_FETCH_COPY=1 still wins over the direct read).

### What only Isaac's boot can show (B)
- Which WindowServer passes really run these pipelines, with which attachments (linear IOSurfaces beside memoryless or
  private ones, pitches): the stand-in restart covers the mixed case, but its cost there (one restart per pass a reading
  pipeline joins) is only measured on the card test.
- The Dock's and notifications' materials (the in-place SkyLight functions), EDR (edr_scale, InPlaceColorOrClampEDR),
  path coverage (path_blit's mask) and backdrop snapshots (inplace_copy): they read zeros on 3.0.48 and read the pass
  now; whether CA's results are then right on screen only a boot shows.
- fixed_frag_lpf_cpf: it reads color(n) only when WindowServer's CA sets fc_framebuffer_fetch = 1 (not readable here).
- If the desktop is blank, flickers or shows wrong materials after a boot with 3.0.49: NVMTL_FETCH_DIRECT=0 in the
  settings file brings back 3.0.48's zeros. Nothing else in WindowServer changed for passes that do not read.

## A. Raster order groups: order in NVK

ONE COUNTER RISE (not a deliberate reproduction): 00:35-00:37 local, the probe run "w1-wrap" (plan-1's per-pixel wait
over 66,000 rectangles of one 8x8 tile, spin bound 2^22) did not signal its fence in 2 s; the probe stopped and exited;
a few seconds later debug.nvrm_chan_recovered went 1 -> 2 and debug.nvrm_chan_kicks reads 2 (xid_count 0, last_xid
still plan-1's 31): NVRM's watchdog kicked and recovered the probe's own channel, still spinning after the process left.
Cause (offline): the wait's chains are 66,000 deep per pixel; spinning later fragments hold the SM slots earlier ones
need (with a 4096-spin bound a quarter of the fragments gave up instead, 704 ms). No unified-log line; WindowServer not
involved (the probe opens NVK directly). The run is taken out of the probe (its header says why). Counters from here:
0/2/0/1. No more GPU work for A after it.

Where it ran: the probe NVK of plan-1 (w31/probe/libvulkan_nouveau_probe.dylib, interlock-probe.patch, unchanged), the
probe binary w32/a1/interlock_probe built from src/tools/vk-interlock (interlock_probe.c, probe.vert, order.frag
(new), probe_spv.h regenerated with ~/nullmoth-claude/toolchain/bin's glslangValidator, GLSLANG_BIN for gen_spv.sh).
Outputs w32/a1/rec-1.txt .. runs-6.txt.

### A1: the runs and the tickets
- New runs (order.frag, NAK_PROBE_INTERLOCK=3: gl_SampleMaskIn = the ticket read at begin): rec-partial (10 hand-made
  rectangles: pixels (0,0) {0,2,6,7}, (1,0) {1,2,7}, (2,0) {5,7,8}, a sliver without pixel centres, a rectangle in
  another tile only), rec-rects (1000 seeded rectangles, 2 triangles each, pixel-centre exact), rec-full (64 full-target
  triangles), rec-wrap (66,000 rectangles over 8x8 tile 0, pixel (0,0) recorded); order-* (the same draws'
  read-modify-writes, unordered, with CPU references); order-msaa (4x target, sample shading off); w1-full, w1-msaa.
  Every fragment recorded: pixel, rectangle, gl_PrimitiveID, ticket, warp serial, the order the tickets arrive in.
- THE TICKET IS NOT PER TILE: it counts per 2x2 QUAD, by conflict batches. Partial (ctrl 6 and 2 alike): (0,0) 0:0 2:1
  6:2 7:3; (1,0) 1:0 2:1 7:3 (no 2: batch 2 did not touch it); (2,0) 5:0 7:1 8:2 (its quad's first is rectangle 5, after
  0,1,2 elsewhere in the tile); (5,5) 7:0. Rectangles 0 and 1 (different pixels of one quad) share ticket 0. Analysed by
  quad (PROBE_TS=2): full-target: +1 per primitive in every quad (64512/64512), one warp per (quad, primitive); rects:
  of 43,925 (quad, ticket) batches 4,608 hold more than one primitive (gl_PrimitiveID), 35,658 of 43,442 consecutive
  primitive pairs of a quad step by 1, 911 do not rise (same batch). Primitives not reaching a quad, and slivers with no
  pixel centre there, do not advance it. Tile size (2 = 16x16, 6 = 8x8) and mode (5 sample, 6 pixel, 7 VPRS, 14 pixel
  unordered) do not change the quad granularity (batches of several primitives: 4,608 / 4,611 / 4,579 in modes 6 / 7 / 5).
- Upper 16 bits wrap cleanly: rec-wrap pixel (0,0): 66,000 of 66,000 recorded, 65,999 consecutive steps right modulo
  65,536, one wrap. The low 16 bits are per quad (one value per quad in full coverage; 0x0000 or 0xfe00 in quad 0 of
  partial), not a coverage or a count.
- The tickets arrive (the atomic right after the read) far out of ticket order: 60-100k inversions per run (rects,
  full), in 946-1024 quads.
- Starting values: the counters persist across renders and processes (a quad's first ticket 0x15..0xef in later runs;
  0 only on a fresh channel's first render). The dispenser method 0x1260 (index:value) moves SOME quads' first ticket
  (0:100 -> some quads start at 0x64; 1:7 -> some at 7), not all; which quads each index serves was not mapped (the probe
  sends one index per render).
- Unordered runs (no wait): order-rects 333-528/4096 exact, order-partial 4093/4096, order-wrap 4032/4096 (tile 0's 64
  pixels wrong), order-msaa 0/4096.

### A2: a wait exact on every run? NO
- Plan-1's per-pixel wait (serving[pixel] == ticket, set by primitive 0, += 1 at the end; now compared modulo 65,536):
  exact where every primitive covers every pixel: w1-full 4096/4096 x3, w1-msaa 4096/4096 x3 (1000 triangles), 0
  give-ups. Cost with the words in DEVICE-LOCAL memory: 1.09-1.21 ms per 1000 full-target triangles (4.1M fragments)
  against 126-134 ms host-visible and 0.12-0.41 ms unordered: about 0.2 ns of GPU time per fragment over unordered when
  every pixel is contended (the plan-1 cost was the host-visible atomics).
- Why no exact design exists from this ticket: a fragment at pixel P with ticket t must wait for the earlier fragments
  at P. P's tickets skip the batches of its quad that do not touch P; a batch can hold several primitives (different
  pixels) and carries no count or pixel set; fragments reach the wait in no particular ticket order (60-100k
  inversions). So a fragment cannot tell "an earlier batch has a fragment at P that has not arrived" from "it has none";
  per-quad serving needs each batch's size, which nothing gives; arrival-order designs fail on the inversions. And a
  render cannot start the serving words at each quad's first ticket: the counters persist, and the dispenser sets only
  some quads per index. Deep chains also starve (the w1-wrap fault above). Stopped at A2, as the brief says.
- What could change this (next): mapping the dispenser's indices (if some set of indices resets every quad at a render's
  begin, the starting value is known) and finding whether the hardware gives a batch's size or a release; either needs
  a probe NVK with more methods, i.e. a change under Mesa's src/nouveau (see A3).

### A3: not done
- No exact design (A2). Also: the Mesa clone (out/nvk-build/mesa/AGENTS.md, CLAUDE.md -> AGENTS.md, since 2026-10-30)
  asks AI agents not to make changes to src/nouveau (it refers to https://nouveau.freedesktop.org/Humanity.html). The
  NVK and NAK patches A3 asks for are changes there. Whether this project's NVK/NAK patches go on being written this way
  is Isaac's decision; this round wrote no NVK or NAK code (the probe patch of plan-1 was only run, not changed).
- NVK offers no VK_EXT_fragment_shader_interlock (as 3.0.48); nothing announced.

### A4: what raster order groups and fragment imageblocks need next
- areRasterOrderGroupsSupported stays NO. Metal's groups need: (1) an exact interlock in NVK (above: not available from
  the ticket on this card); (2) the plugin's half: [[raster_order_group(n)]] on textures and buffers read and written in
  a fragment, the translator's lowering (stage_input imageblock_data / BeginInvocationInterlockEXT and
  EndInvocationInterlockEXT around the accesses of a group, PixelInterlockOrderedEXT) taken by both roads, and the
  encoder's barriers between draws that touch the same group's resources (memoryBarrierWithScope:MTLBarrierScope
  RenderTargets/Textures in a pass); (3) a card test proving order per group before anything is announced.
- Fragment imageblocks (not bound): they need tile memory per pixel that a fragment's [[imageblock_data]] reads and
  writes in primitive order: on NVK that is the same ordering problem (an exact interlock) plus storage for the block
  (a per-pass buffer or the colour attachments as in tile shading's emulation); the translator's stage_input
  imageblock_data lowering and the road's tile functions (round 20, ib_* kernels) are the starting point.

## D. Metal's debug layer: a visible function table reflected as one (commit 71ca6782)

- Cause: the library's text (fn->_air) carries a kernel's visible_function_table argument as an 8-byte air.buffer
  ("ulong", the translator's form for the link), and a linked kernel's text calls the table through the link's
  dispatcher "@metal2vulkan.linked.table.p<parameter>.dispatch.<n>"; the pipeline reflection named the argument a buffer
  (type 0), and Metal's debug layer reported "incorrect Buffer binding at index 3 for t[0]" (and "has space for 2 bytes,
  but argument has a length(8)") at every dispatch.
- Fix (plugin only): nvmtl_air_names records "vft:<index>" for a buffer argument whose parameter is a table (type name
  visible_function_table, the link's dispatcher named after it, or the first operand of a table intrinsic, through
  defined helpers: nvmtl_air_table_params); nvmtl_reflection_arguments (compute and render reflections) hands out a
  MTLBindingTypeVisibleFunctionTable binding there; the function's own argument list (the encoders') is unchanged; a
  linked kernel is reflected as the descriptor's function.
- Test: tools/debug-layer/dl_vft.metal + debug_layer_test.m vft-refl (through the layer), vft-base (no layer), vft-run (a
  dispatch through the layer against the CPU), run.sh's vft-layer (no such message). Before (plugin at b9b65d83,
  w32/d/before): vft-refl FAIL (type 0), vft-layer FAIL (1 message) on both roads; after (w32/d/after9): all pass, both
  roads; plugin_run's vft_k vft_h vft_tex under the layer: 3/3 each road, 0 such messages (w32/d/vft). The mesh family
  answer is not changed.

## THE END
- Full set once (w32/cp-runs.sh -> logs/plan2/cp-runs.txt, 00:50-00:59; dev plugin w32/plugin-dev-end = src 71ca6782,
  the tree's NVK out/nvk-build = nvk-5c (unchanged this round), translator w28/inst; running kernel 3.0.45, installed
  bundle 3.0.48 (Isaac's install, not booted)): plugin set road 218 pass / 7 skipped, SPIR-V 217 / 8 (as round 23 and
  plan-1); robust compute 115 / 2 both roads; render dumps 75 + 74, 83 compared, 0 different; fetch tests (r_fetch,
  r_fetch_mrt, r_fetch_noatt, r_rog) direct / zeros / copies 4/4 each, both roads, direct dumps the same on both roads;
  WindowServer marker trio passes; tools/fetch-direct PASS (direct 10/10, zeros all FAIL as expected, on 10/10, both
  roads; cost as in B: direct 1.47-1.98 ms / 200 full-target draws, 0.87-0.99 ms / 200 64x64, zeros 0.59 / 0.03-0.04,
  copies 4.2-12.3 / 3.7-11.9, mixed pass 2.6-3.3 against 111.8 with copies); shared events PASS (on-nir, on-spv, off,
  nowake); debug layer 9/9 both roads, vft-layer 0 messages; vft_k vft_h vft_tex under the layer 3/3 both roads, 0
  incorrect-binding messages. Counters 0/2/0/1 before and after every run; WindowServer logged no GPU line.
- Host tests that cover the change: test_switch_registry 0 failed, switch_registry.py check 0 problems,
  test_air_nir_plugin ok, test_a8_framebuffer_fetch ok, test_fetch_copy ok (toolchain glslang), test_graphics_bindings
  PASS, test_draw_cache PASS, test_ds_skip PASS, test_gl_uniform_index PASS.
- Sweeps (CPU only; NVK and the translator unchanged): w32/sweeps.sh p2 -> logs/plan2/*-p2.* (00:49-01:13): every
  summary the same as round 23's (logs/r23/*-5c.txt): the cache 5,960 equal, 4,852 refused (2 crashes, as before),
  WindowServer 195 of 211, the constant sets 26, 193 and 456 equal, the plugin form 4,652 equal, 57 different, 14 not
  reflected, 19 refused. Counters 0/2/0/1 before and after each.
- Package 3.0.49: w32/package.sh (logs/plan2/package-3.0.49-build.log, 2 min, 0 warnings; plugin release build sha
  92d5edfb) from the working tree of 71ca6782 with only the docs uncommitted (commit object 98d1d58a in
  NULLMOTH-LOCAL-BUILD.txt); w32/sign.sh into w32/signed (leaf 42d3da3a..., check_package: 587 files):
  w32/signed/nullmoth-nvidia-3.0.49-air2nir.tar.gz, 417,197,849 B, sha256
  1742268eef1ade3bf910fd764da8c6bd0fd1445ed14aab364634ec25f748b728. NOT installed.
- caffeinate off at the end (pid in w32/caffeinate.pid).

## NEXT (for the next round)
- Isaac's decisions: (1) how NVK/NAK work goes on given Mesa's AGENTS.md (no AI changes under src/nouveau): A3 and any
  frontend (nvk/air) work wait for it; (2) a boot with 3.0.49 to see shared events and the direct fetch read in
  WindowServer (escapes NVMTL_SHARED_EVENT_HANDLES=0, NVMTL_FETCH_DIRECT=0 in the settings file).
- Raster order groups: only with a ticket design that is exact (A2): map the dispenser's indices and look for a batch
  size or a release in the hardware; nothing in the plugin until then.
- Debug layer: the mesh family answer (not to be changed without a decision), "encoding in progress", "not a
  MTLTextureImplementation", argument buffers behind the layer (plan-1's list).
