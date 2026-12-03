# Plan-1 (w31) progress

Brief: w31/instructions.txt. Source: src at 9dc0ebf2 (branch claude/project-thread-gxf7qa). Installed driver 3.0.45
(3.0.47 in w30/signed is Isaac's to install). caffeinate pid in w31/caffeinate.pid (started 2026-12-01 ~04:05Z).
Counters 0/0/0/0 at the start.

## A. Interlock probe

Tools: src/tools/vk-interlock (run_probe.sh, interlock_probe.c: 64x64 target, 1000 triangles, 3 repetitions).
- Tree NVK: w31/probe/nvk-tree.dylib (copy of out/nvk-build/libvulkan_nouveau.dylib = round 23's nvk-5c).
- Probe NVK: w31/probe/build-probe-nvk.sh -> w31/probe/libvulkan_nouveau_probe.dylib. APFS clone of out/nvk-build/mesa
  (without its build dir) and ogkm into w31/probe/nvk, interlock-probe.patch applied (clean), build_nvk.sh's own meson
  line, 1275 steps, 0 warnings, ~2 min. Never packaged/signed/installed; only interlock_probe opens it.
- Binary: w31/probe/bin/interlock_probe. Runs: PROBE_WORK=$PWD/w31/probe/bin
  PROBE_VULKAN_INCLUDE=$PWD/out/nvk-build/mesa/include PROBE_STAGES=n src/tools/vk-interlock/run_probe.sh
  $PWD/w31/probe/nvk-tree.dylib $PWD/w31/probe/libvulkan_nouveau_probe.dylib

### Stage 0 (w31/probe/stage0.txt), tree NVK, interlock not offered
- none-sum: exact 0/4096 in 3/3, per-pixel 196..285 of 1000 (75-80% of updates lost); 0.12 ms (0.78 first).
- none-hash: exact 0/4096 in 3/3.
- none-disjoint: exact 4096/4096, 0.04 ms.
- none-tickets (16 triangles): exact 0/4096 (2..5 of 16); gl_SampleMaskIn = 1 for every fragment.
- Counters 0 before and after.

### Stage 1 (w31/probe/stage1.txt), probe NVK, NVK_PROBE_INTERLOCK=1 (begin/end compiled to nothing)
- lock-sum 0/4096 (119..190), lock-hash 0/4096, lock-disjoint 4096/4096 0.02-0.05 ms. Same as stage 0 (unordered).

### Stage 2 (w31/probe/stage2.txt), the control method 0x1224 alone
| value | meaning | lock-sum exact | per-pixel range | lock-hash exact | lock-disjoint |
|---|---|---|---|---|---|
| 2 | by pixel, 16x16, ordered | 0/4096 x3 | 493..560 | 0/4096 x3 | 4096, 0.03 ms (1.9 first) |
| 6 | by pixel, 8x8, ordered | 0/4096 x3 | 650..975 | 0/4096 x3 | 4096, 0.03 ms (1.5 first) |
| 1 | by sample, 16x16 | 0/4096 x3 | 493..551 | 0/4096 x3 | 4096, 0.03 ms |
| 10 | by pixel, 16x16, unordered | 0/4096 x3 | 490..548 | 0/4096 x3 | 4096, 0.03 ms |
- The method alone does not order: never exact. It does change the hardware's scheduling: about half the updates
  lost (values 1, 2, 10) instead of 75-85%, and with 8x8 tiles (6) only 3-35% lost. No fault, counters 0.

### Stage 3 (w31/probe/stage3.txt), READS_INTERLOCK_TICKET (NAK_PROBE_INTERLOCK=4)
- alone: lock-sum 0/4096 x3 (122..186), lock-hash 0/4096: as stage 1. With the method (2): 494..554, as stage 2.
  READS_INTERLOCK_TICKET changes nothing. lock-disjoint 4096, 0.04 ms. No fault.

### Stage 4 (w31/probe/stage4.txt), the ticket read (S2R 0x0f at begin; gl_SampleMaskIn = the ticket)
- lock-sum/hash as stages 1/2 (not exact: nothing waits). No fault.
- Tickets (16 triangles over the 64x64 target, every pixel covered by every triangle):
  * no method: per pixel 0x01b60000 x5 then 0x01b70000 x11 at (0,0); 0x01b30001.. at (17,9); not rising per
    primitive at any pixel (0/4096); range 0x1a40020..0x1b74c00.
  * method 2 (by pixel, 16x16 tiles): the upper 16 bits rise by exactly 1 per primitive at EVERY pixel (4096/4096):
    (0,0) 0x177c..0x178b, (17,9) 0x1779..0x1788, (63,63) 0x1770..0x177f; the lower 16 bits are constant per pixel and
    the same within a 16x16 tile ((0,0) and (1,0): 0x0000; (17,9): 0x0001; (63,63): 0xf0b3): a tile id. The start
    differs by tile.
  * method 6 (8x8 tiles): also rising by 1 per primitive at every pixel (4096/4096), every tile starting at 0x1770;
    low half (8x8 tile ids): (17,9) 0x0092, (63,63) 0xfcf7.
  So the ticket is a per-tile order number (upper 16 bits), +1 per primitive covering the tile, given only with the
  control method's conflict detection on; its tile follows the method's tile size.

### The one experiment: a wait in the probe's shader (copy w31/probe/wait: wait.frag, wait_probe.c)
- serving[pixel] (host-visible storage buffer) starts unset; primitive 0's fragment sets it to its ticket (upper 16
  bits); each fragment spins (atomic read, bounded at 4,000,000 spins, a give-up counted) until serving == its ticket,
  read-modify-writes, serving += 1. Method 6, NAK_PROBE_INTERLOCK=3.
- 16 triangles (wait-16.txt): lock-sum EXACT 4096/4096 x3, lock-hash EXACT 4096/4096 x3 (primitive order), 0 give-ups,
  3.7-3.8 ms (the unordered run: 1.0-1.2 ms).
- 1000 triangles (wait-1000.txt): lock-sum EXACT 4096/4096 x3 (every pixel 1000), lock-hash EXACT 4096/4096 x3 (=
  262015092), 0 give-ups, 133-136 ms (unordered: 0.12-0.2 ms). lock-disjoint in that run: STOP, the fence did not
  signal in 2 s, counters unchanged, no kernel line: the shader's own flaw (in the disjoint draw no pixel sees
  primitive 0, so every fragment spun to the 4M bound); rerun once with "the pixel's only primitive sets serving"
  (wait-1000-disjoint.txt): lock-disjoint exact, 0 give-ups, 131.6-132.1 ms against none-disjoint 0.02-0.12 ms.
- No GPU fault in step A (counters unchanged from 0/1/0/1, the one rise of this round being step D's).

### A's answers
(a) The control method alone never makes lock-sum or lock-hash exact (0/4096 in every repetition, values 2, 6, 1, 10);
    it changes the scheduling: lost updates 75-85% without it, ~50% with 2/1/10, 3-35% with 6 (8x8 tiles).
(b) READS_INTERLOCK_TICKET changes nothing measurable, alone or with the method.
(c) The ticket is per tile and per primitive: with conflict detection on, its upper 16 bits rise by exactly 1 per
    primitive at every pixel (4096/4096), the lower 16 bits are the tile (16x16 or 8x8, as the method says); with 8x8
    tiles all tiles start at the same number. Without the method it does not follow the primitive.
(d) With the method or the ticket alone, lock-disjoint 0.03-0.05 ms = none-disjoint 0.04 ms: different pixels are not
    serialized. With the in-shader wait, disjoint pixels cost as much as full overlap (131.6 ms against 133 ms for 1000
    full-target triangles; unordered 0.02-0.12 ms): the wait's cost does not come from waiting (0 give-ups, one
    fragment per pixel) but from the per-fragment atomics, here on a host-visible buffer.
    A per-pixel order number exists and an in-shader wait on it gives exact primitive order for 16 and 1000 triangles.

## B. Framebuffer fetch in WindowServer (census)

Sources: WindowServer's own caches (C/ and T/ under /var/folders/zz/zyxvpxvq...) are _windowserver-only (Permission
denied, no sudo). Its log in this boot (w31/logs/ws-boot.log, 33 NullMoth lines: a release plugin logs only failures and
notices) names one colour-reading function at run time: "SPIR-V road in WindowServer: fragment fixed_frag_lpf_cpf".
So the census is of WindowServer's functions on disk (SkyLight's SkyLightShaders.air64.metallib and QuartzCore's
default.metallib, split in r6/ws: 211 functions, 143 modules with fragments), with w31/fbfetch/colour_inputs.py
(output w31/fbfetch/census-disk.txt), plus the 34 real fixed_frag function-constant records of the user processes'
CoreAnimation (r12/b1/ca-fc.txt, from the plugin's .fcwarm).

Colour inputs (an input argument of kind air.render_target), 14 functions:
| function (module) | input | read | road (ws-rsweep-5c) |
|---|---|---|---|
| fixed_frag_lph_cph / lph_cpf / lpf_cpf (qc m004-m006) | dest_0..2 = color(0..2), each under a function constant (has_dest_n) | only when fc_framebuffer_fetch (fc 4) = 1 and the dest/memoryless constants ask; then a phi chosen by a switch on a field of a constant buffer (uniform) | refused without constants (stage input under FC) |
| edr_scale_lpf / lph (qc m061, m158) | color(0) float4/half4 | entry, every path (rgb, alpha) | KSELF SAME |
| path_blit_frag_lpf / lph / eo_lpf / eo_lph (qc m072/m073/m169/m170) | color(2) float, the "mask" output of its own pass (3 outputs: color0, color1, mask) | entry, every path (fabs / x-1: coverage accumulation) | DSC |
| inplace_copy_lpf / lph (qc m076, m173) | color(0) | entry, every path: written to a texture at the pixel (no colour output): the backdrop snapshot | DSC |
| InPlaceAlphaUnpremultiply, InPlaceSover (skylight m004, m005) | color(0) | entry, every path | DSC |
| InPlaceColorOrClampEDR (skylight m006) | color(0) | entry, every path, and again in branches on a 9-byte constant buffer (uniform) | DSC |

- fixed_frag: has_dest_n is computed from fc_framebuffer_fetch: with it 0 the inputs do not exist and CA reads the
  destination through attachment textures (fc_has_attachment_n, read_texture_2d at the pixel). All 34 real records of
  the user processes have fc_framebuffer_fetch = 0 (9 with fc_has_attachment_0 = 1). Whether WindowServer's CA sets it
  to 1 cannot be read here (its cache is closed); the run-time log line above shows fixed_frag_lpf_cpf is drawn.
- Linear attachments: not observable without WindowServer's cache or a debug plugin there. By the code: IOSurface and
  buffer textures are linear aliases (nvk_image.linear); a pass of a linear target with any tiled attachment, a depth
  or stencil attachment, or a pitch/offset not 128-byte aligned is drawn by NVK through a tiled shadow. path_blit's
  pass has three colour attachments (two colours and the float mask): if the surface is one of them and the mask is a
  private/memoryless image, the pass is mixed and a direct read of the linear image is stale. The in-place functions
  (edr_scale, InPlace*, inplace_copy) are one-attachment passes: linear alone and aligned = NVK draws the linear
  image itself and a read of it after a barrier sees the earlier draws.
- Every WindowServer image is created with SAMPLED usage (nvmtl_vk.c image creation adds it), so an attachment's own
  view can be bound as a sampled image without a usage change.

Design note: a direct read for the reading pipelines only (no code this round)
- Pipeline: the SPIR-V road's module rewritten as fetch-by-copies does (nvmtl_spirv_fetch_to_texture: the subpass
  input becomes a sampled 2D image at set 3, binding 192+n, OpImageFetch at FragCoord.xy, LOD 0); the road the same
  with NVMTL_AIR_NIR_FETCH_COPY (ABI 13 reads it so). Only pipelines with a non-zero colour-input mask change; passes,
  image usage and every other pipeline stay as with fetch off (the global input-attachment declaration, GENERAL layout
  for every colour attachment and the per-triangle split are what "fetch on for every pass" changed when the desktop
  blanked).
- Draw: instead of ending the pass and copying (nvmtl_vk_fetch_copy), bind at set 3 the open pass's own colour view
  (c->fetchview[n], the dummy image for an attachment the pass lacks) as SAMPLED_IMAGE in GENERAL, behind the barrier
  nvmtl_fetch_barrier sends (COLOR_ATTACHMENT_OUTPUT -> FRAGMENT_SHADER, COLOR_ATTACHMENT_WRITE -> a read, by region),
  with dst access SHADER_READ instead of INPUT_ATTACHMENT_READ. Vulkan calls this a feedback loop: the attachment's
  layout must allow it (GENERAL, or VK_EXT_attachment_feedback_loop_layout's layout and pipeline flag); on NVK it is
  what input attachments are lowered to anyway (a texel fetch of the same image after a texture-cache invalidate).
- Overlap inside one draw: as today (triangles of one draw that cover the same pixel race), so the small-list split
  (nvmtl_fetch_split) would be needed for these draws only.
- Linear + mixed passes: the read must go through the tiled stand-in nvmtl_vk_cmd_begin_pass already makes with
  fetch on, but a reading pipeline may join a pass begun by a non-reading one (compatibility ignores the fetch mask):
  either restart that pass as a stand-in pass when a reading pipeline joins it, or keep the copy for that case only.
- A card test as a normal process CAN prove: the value a draw reads is what the earlier draws of the same pass wrote
  (tiled target; linear target alone with aligned pitch; linear + tiled through the stand-in; BGRA8, RGBA16F, R16F/
  R32F mask formats; a 3-attachment path_blit-like pass reading color(2); an inplace_copy-like read written to a
  texture), the barrier's cost per draw against the copies, and no fault. It CANNOT prove: which passes WindowServer
  really draws with these pipelines (attachment kinds, pitches, memoryless images), whether WindowServer's CA sets
  fc_framebuffer_fetch, what blanked the desktop with fetch on everywhere, or the Dock/notification materials
  themselves: that needs a boot with an opt-in boot-arg, which is Isaac's to decide.

## C. Metal.framework: IO command queue, shared events

Programs (w31/metalfw): introspect.m (objc_getClass, class_copyMethodList/IvarList, class_getSuperclass,
objc_copyClassList only; output introspect*.txt), iotest.m, evprobe.m, sevtest.m. Counters 0 before and after each.

(1) IO command queue. The device (NVMTLDevice : MTLIOAccelDevice : _MTLDevice) answers YES to
newIOCommandQueueWithDescriptor:error:, newIOFileHandleWithURL:error:, ...compressionMethod:error: and the older
newIOHandleWithURL: pair, all implemented in MTLIOAccelDevice (Metal.framework); they make MTLIOAccelIOCommandQueue,
MTLIOAccelIOHandleRaw and MTLIOAccelIOHandleCompressed. _MTLIOCommandQueue's ivars show how it works over the driver:
a _gpuQueue (the device's command queue), a _gpuEvent (the device's newSharedEvent, NVMTLSharedEvent here), an
MTLSharedEventListener and scratch buffers. iotest (installed 3.0.45, MTLCreateSystemDefaultDevice): a 256 KiB file
written, and an LZ4 file of it (MTLIOCreateCompressionContext, 64 KiB chunks, 165,851 B, status 0), each loaded through
one IO command buffer into a shared buffer, a private buffer, CPU memory (loadBytes) and a private 256x256 RGBA8
texture, the private ones read back by a blit: all 8 comparisons EQUAL, IO command buffers complete in 15.5 ms (raw) and
22.8 ms (LZ4). So MTLIOCommandQueue already works on the driver; nothing to build.

(2) Shared events. Classes (introspect.txt): MTLSharedEventHandle (NSObject, NSSecureCoding; ivar _priv
{eventPort, label, labelTraceID}; -initWithSharedEvent:, -eventPort, -label, -labelTraceID); IOSurfaceSharedEvent
(IOSurface.framework, NSSecureCoding; ivars _eventPort, _signaledValue (a mapped read-only u64), _globalTraceObjectID,
_eventOptions; -init, -initWithOptions:, -initWithMachPort:, -eventPort, -signaledValue, -setSignaledValue:,
-notifyListener:atValue:block:, -waitUntilSignaledValue:timeoutMS:); Metal's own _MTLSharedEvent is a subclass of
IOSurfaceSharedEvent adding -device, -label, -newSharedEventHandle, -initWithSharedEventHandle: and the IOAccel kernel
command encoders (encodeKernelSignalEventCommandArgs...), which our command buffers do not use. _MTLDevice has
newSharedEventWithMachPort: and newSharedEventWithOptions:. NVMTLSharedEvent (NSObject) had no port.
- evprobe handle: -[MTLSharedEventHandle initWithSharedEvent:] sends the event -eventPort, -label, -labelTraceID (a
  recording proxy), and the handle's -eventPort is the event's port.
- evprobe parent: an IOSurfaceSharedEvent's port handed to a child (mach_ports_register before posix_spawn,
  mach_ports_lookup there), opened with -initWithMachPort:: the parent's CPU signal of 1 ran the child's listener
  block; the child's signal of 2 ended the parent's wait. So the kernel event works between processes without the GPU.
- Implemented (plugin, opt-in NVMTL_SHARED_EVENT_HANDLES=1, default off = nil as before): NVMTLSharedEvent gets an
  IOSurfaceSharedEvent (_shared) when its first handle is made (value carried over) or from a handle
  (nvmtl_shared_event_import, the device's newSharedEventWithHandle:); -eventPort, -labelTraceID; -newSharedEventHandle
  = [[MTLSharedEventHandle alloc] initWithSharedEvent:self]; signaledValue/listeners/CPU waits go to the shared event,
  -setSignaledValue: sets it there and signals the local storage (local listeners, the local pump); a command buffer
  that waits on a value not reached asks -nvmtlWakeWhen: (NVMTLEventSync.m nvmtlAdvancePart) for a shared-event
  listener that pumps this process's buffers.
- sevtest (dev plugin w31/plugin-dev-c over the tree NVK, two processes, sevtest-on.txt): PASS. The child's event is an
  NVMTLSharedEvent from the parent's handle; parent CPU 1 -> child listener ran with its own event; child command
  buffer (wait 2, fill, signal 3) held while the parent read 1, parent CPU 2 -> child's GPU signal of 3 seen by the
  parent 0.9 ms later, buffer filled, status completed after 982 ms (the parent's 1 s pause); parent GPU signal 4 ->
  child listener at 4 ran. Counters 0 in both. Off (sevtest-off.txt): handle nil, newSharedEventWithHandle: nil.
  Negative control (w31/plugin-dev-nowake, the wake line taken out, sevtest-nowake.txt): the child's command buffer
  never completed (status committed after 10 s): the wake is what releases a wait on another process's signal.
- NOT IN THE TREE: the tree's switch rule (tools/switch_registry.py check) refuses an opt-in ("an improvement ships ON
  and needs no switch ... an opt-in is what this check exists to refuse"), and ON by default reaches WindowServer
  (Core Animation may hand an app's handle to it; its import and GPU waits on another process's signal are not tested
  on the desktop). So the change is kept as w31/c-shared-events/shared-events.patch (plugin/NVMTLObjects.h/.m,
  NVMTLDevice.m, NVMTLEventSync.m; it applies on the plan-1 commit) with its test w31/c-shared-events/
  shared_event_test.m; shipping it ON (with one escape) is Isaac's decision after a boot with it.

## D. MTL_DEBUG_LAYER over the plugin tests

How: plugin_run wraps its device in Metal's MTLDebugDevice when MTL_DEBUG_LAYER=1 (initWithBaseObject:parent:, as
MTLCreateSystemDefaultDevice does; the harness unwraps -baseObject where it reads the plugin's ivars), errors and
warnings logged (MTL_DEBUG_LAYER_ERROR_MODE/WARNING_MODE=nslog) so the whole set runs. w31/d/runs.sh (dev plugin, tree
NVK, w28/inst translator, w27/extra), w31/d/msgs.py (each message with the test that printed it), w31/d/before.sh (the
set with the plugin before the fixes, going on past each test that makes the layer abort). Probes that found the
causes, CPU only: w31/metalfw/dbgprobe.m (recording proxies on device, queue, command buffer, encoder), fq.m
(feature queries), abprobe.m (argument encoder), ml.m (method lists).

Without the layer: plugin-dev-c (round 23 + C) and plugin-dev-f (+ the D fixes): road 218 pass / 7 skipped, SPIR-V 217 /
8, as round 23. With the layer, plugin-dev-f: road 217 + ab_encoder FAIL (no argument encoder: not dispatched), SPIR-V
216 + the same; counters unchanged (w31/d/f, msgs-*.txt, msgs-*-bytest.txt).

ONE GPU FAULT (not deliberate): 23:34:03, plugin_run with the layer (plugin-dev-d), test ab_encoder on the road: the
layer made no argument encoder (it found no buffer argument in the function: the SPI below answers nil), the harness
dispatched anyway, the kernel read an unwritten argument buffer: Xid 31 on plugin_run's own channel, "channel slot 1
rebuilt after a channel loss: 1 flush dropped" (driver log), counters 0/0/0/0 -> 0/1/0/1. No WindowServer line.
plugin_run now refuses to dispatch when an argument encoder was not made (FAIL "an argument encoder was not made").

Fixed in the plugin (each "a wrong answer of ours", each checked by tools/debug-layer/run.sh on both roads: 7/7 with
plugin-dev-f; the plugin before them aborts at "texbuf"):
1. -featureQueries nil (_MTLDevice's -initFeatureQueries, run by Apple's drivers, not by ours): the layer failed every
   feature check: "(null) is not supported on this device" (logged per dispatch in grid2d_indirect, and a failed
   ASSERTION, process abort, at every texture made from a buffer: tex_query, tex_buffer, tex_null_tbuf, ...). Now
   _MTLDeviceFeatureQueries from the device's own answers: supportForFeature: YES for the 12 features the device claims
   (BC, 32-bit float filtering, int64, pull-model interpolation, ...), NO for the other 219, as nil answered every one.
2. -[NVMTLTexture numFaces] (the forwarding net's SPI stub answered 0): every copy to or from slice 0 was "Copy From
   Buffer/Texture Validation / destinationSlice(0) must be < (0)" (22 compute tests: ca_vblur_*, ib_*, tex_*, ...).
3. reflection textureType: nvmtl_textype_for_shape searched the texture_shape object's description for "Array"/"3D";
   the object says arrayed=1 / D3, so 2D arrays, 3D, cube arrays, 2DMS, 1D and texture buffers were reflected as 2D
   ("incorrect type of texture (MTLTextureType2DArray) bound ... (expect MTLTextureType2D)": tex_cube, tex_array3d,
   lv_array, ib_layer). Both roads' reflection (the frontend's and the translator's give the same object).
4. -[NVMTLCommandBuffer isCommitted] (SPI stub answered NO): "waitUntilCompleted on uncommitted command buffer" after
   every commit.

Left, listed (with the layer, plugin-dev-f, road; the SPIR-V road the same with one test fewer):
- Kind 1, the test's own: "unused binding in encoder at Buffer/Texture/Threadgroup/Sampler index n" (fc_kernel_*,
  fc_gate_*, fc_nogate, fc_refuse, stage_in_k, tg_arg, tex_bicubic, tex_cube_arrw, tex_cube_rwk, tex_null*, tex_write,
  tex_fence; End Encoding: r_mesh*, r_linksamp, r_texlocal, r_argbuf, r_argbuf_reuse, r_k18b), align_misaligned and
  r_oob_misaligned (misaligned offsets on purpose), r_dummy_rw ("missing Buffer binding": unbound on purpose), r_rog
  (a texture read without ShaderRead usage), ab_encoder's sampler without supportArgumentBuffers, "endEncoding without
  use" (ib_*: 7).
- Kind 2, the driver answers what the layer does not expect (not fixed):
  * "encoding in progress" at every commit (3410 in 213 tests; 35 more as RenderCommandEncoder Validation): the layer
    asks the base command buffer nothing first and the ended encoder only -commandBuffer (it answers its command
    buffer); cause not found without reading the layer's code.
  * "texture is not a MTLTextureImplementation" (886, 105 render tests) and "resolveTexture is not ..." (r_spos): the
    layer wants Apple's own texture class for render-pass attachments; NVMTLTexture is an NSObject.
  * mesh (r_mesh* 8 tests): "Object and Mesh shader stages is not supported on this device" (686), "device does not
    support mesh shaders", "vertexFunction functionType is not a MTLFunctionTypeVertex": the plugin draws mesh
    pipelines (compute emulation) while its family/feature answers say no mesh.
  * vft_k, vft_h, vft_tex: "incorrect Buffer binding at index 3 for t[0] ... length(4) ... argument has a length(8)":
    the pipeline's reflection is the linked kernel's (nvmtl_link_kernel), where the table is an 8-byte ulong buffer;
    the fix is to reflect the descriptor's function (its AIR names the argument air.visible_function_table).
  * ab_encoder: the layer asks the function -reflectionWithOptions:binaryArchives: and -newArgumentEncoderWithBuffer
    Index:reflection:binaryArchives: (SPI stubs: nil), finds no buffer argument and makes no encoder.
- Kind 3, crash in the layer: answering those two (and an argument's -dataTypeDescription) lets the layer go on to
  StructType::initWithStructType(MTLStructType*) on our NSObject struct type: EXC_BAD_ACCESS at 0xffffffffffffffec in
  MetalTools (abprobe, CPU only; the answers were taken back out). Before fix 1: MTLValidateFeatureSupport's failed
  assertion (process abort) at every texture made from a buffer.

## NEXT (for the next round)
- Raster order groups: build the ordering into the driver from A's measurement: the control method (6: by pixel,
  8x8 tiles) at the pass, NAK reading the ticket (S2R 0x0f, READS_INTERLOCK_TICKET) at beginInvocationInterlock and a
  wait on a per-pixel "serving" word until it equals the ticket, += 1 at end. First measure the wait's cost with the
  serving words in device-local memory (here they were host-visible: 131 ms for 1000 one-pixel triangles even with
  no waiting), then where the first ticket of each pixel comes from without primitive 0 (the dispenser method 0x1260,
  or the tile's base), the ticket's 16-bit wrap, and what Metal's [[raster_order_group(n)]] needs per group.
- Debug layer: the reflection of a linked kernel should be the descriptor's function's (vft_*); the mesh family answer
  against the emulated mesh pipelines; "encoding in progress" and "not a MTLTextureImplementation" need the layer's
  expectations understood (its class checks); argument buffers behind the layer crash in MetalTools' StructType
  conversion of our NSObject reflection types.
- Shared events: decide shipping (w31/c-shared-events: ON with one escape, after a boot); B's direct read: a card test
  of the design note, then an opt-in boot (Isaac's decision).

## THE END
