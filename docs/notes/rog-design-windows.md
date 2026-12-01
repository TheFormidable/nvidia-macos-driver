# Raster order groups: what NVIDIA's own driver does, measured on Windows (round 24, design)

Metal's raster order groups need fragments of one pixel to read and write in primitive order. On this card (GB207) the
plan rounds measured what the hardware gives NVK (docs/notes/plan2-progress.md, A1 to A4): an ordering ticket per 2x2 quad
by conflict batches, which no exact wait can be built on, and no way to learn more without changing NVK and NAK
(src/nouveau), which Mesa's AGENTS.md asks AI agents not to do. NVIDIA's own driver orders fragments exactly
(VK_EXT_fragment_shader_interlock, pixel_interlock_ordered) on the same hardware. This note is what to run on Windows,
with NVIDIA's driver, to learn how it does it, so that the Mac's NVK can be made to do the same: by whoever writes that
NVK code, and only if Isaac decides it is written. Nothing here runs on the Mac.

## What to run

`tools/vk-interlock/win/interlock_probe_win.c`: tools/vk-interlock's test through the Vulkan loader on NVIDIA's own
driver (the vendor 0x10de device; `PROBE_DEVICE=k` takes another). The shaders are committed as SPIR-V (`win_spv.h`,
made by `gen_win_spv.sh` from `win_probe.vert` and `win_probe.frag`), so Windows needs only a C compiler and the Vulkan
SDK's headers:

```
cl /std:c11 /O2 /I"%VULKAN_SDK%\Include" interlock_probe_win.c
set PROBE_OUT=C:\probe-out
interlock_probe_win.exe > C:\probe-out\runs.txt
```

`PROBE_REPEAT` (default 3), `PROBE_N` (default 1000 full-target triangles), `PROBE_SEED` as on the Mac. Run names on the
command line pick runs. Send back `runs.txt` and the folder (`exec-*.txt`, `cache-*.bin`) with the driver's version.

Every run is one draw into a 64x64 target; every fragment does a read-modify-write of one counter word in the critical
section of the run's interlock mode (or bare), and the words are checked against the CPU's reference: `exact k/K` with
the GPU's time of the draw (timestamps) and the submission's wall time. The hash runs (`v * 31 + prim + 1`) are right
only in primitive order; the sum runs (`v + 1`) in any order without lost updates.

| runs | what they tell |
|---|---|
| none-sum, none-hash, lock-sum, lock-hash, unord-sum, unord-hash | the baseline: bare must lose updates; pixel_interlock_ordered must be exact on both; unordered exact on sum, not necessarily on hash |
| none-disjoint, lock-disjoint | the lock's cost when no two fragments share a pixel: whether it serialises different pixels |
| order-rects, order-partial, order-wrap, order-msaa | the Mac's plan-2 draws (1000 seeded rectangles, the partial-tile set, 66,000 rectangles over one 8x8 tile, a 4x target): must all be exact under the driver's interlock; their GPU times against plan-2's |
| rec-partial, rec-rects | every fragment recorded in the order it entered the section: per pixel the entries must be in primitive order (the count printed must be 0), and the coverage masks it saw |
| gran-quad-{none,pixel,unord} | 4 one-pixel triangles per 2x2 quad, each on another pixel, all writing the quad's word: exact under pixel_interlock_ordered only if fragments of different pixels of one quad wait for each other (the hardware's granularity is the quad, as the ticket's is on the Mac) |
| gran-tile8-*, gran-tile16-* | the same over 8x8 and 16x16 tiles: exact only if the wait is per tile |
| gran-sample-{none,pixel,sample,sunord} | a 4x target with sample shading: every sample enters the section, only sample prim % 4 writes the pixel's word: exact under pixel_interlock (samples of a pixel wait for each other), lost updates under sample_interlock if it orders only the same sample |
| gran-rate-pixel | shading_rate_interlock_ordered on the quad probe (skipped where the feature is not offered) |

## What it must find

1. **Granularity**: pixel, quad, tile or sample, from the gran-* runs (a lost update on a probe means the interlock does
   not make those fragments wait for each other). The Mac's ticket counts per quad; if NVIDIA's exact interlock is also
   per quad, the hardware orders quads and the driver adds nothing per pixel.
2. **Order**: rec-* and the hash runs. Exact primitive order per pixel on every run (and per sample under
   sample_interlock).
3. **Cost**: lock-disjoint against none-disjoint (nothing conflicts) and lock-sum against none-sum (everything
   conflicts), and order-* against the Mac's plan-2 numbers (an exact wait there cost about 0.2 ns of GPU time per
   contended fragment with its words in video memory, w1-full).
4. **The instruction the interlock compiles to, its operand and where it sits**: what the driver emits at
   beginInvocationInterlock and endInvocationInterlock (a dedicated instruction, a barrier on a scoreboard, a read of
   the ticket special register the Mac's probe reads with S2R 0x0f, a loop on memory), what it waits on (the ticket,
   a pixel or quad address, a counter), and what the pipeline's shader header or the 3D class's state says
   (SET_PIXEL_SHADER_INTERLOCK_CONTROL, 0x1224 of clb197.h, was the Mac probe's method: does the driver's pipeline set
   it, and to what). Compare the pixel, sample and unordered variants: the differences are the operand and the
   granularity.

## Reading the compiled code of one's own shader

Each needs checking on the driver installed; none is known to work there yet.

- **VK_KHR_pipeline_executable_properties**: the program enables it when offered and writes, for every pipeline,
  `exec-<mode>-<samples>.txt`: the statistics and internal representations the driver returns (NVIDIA has given
  statistics such as register counts; whether it gives a disassembly as an internal representation is to be seen).
- **Pipeline cache data**: `cache-<mode>-<samples>.bin` is vkGetPipelineCacheData of a cache holding only that pipeline.
  NVIDIA's format is not documented; the machine code may be inside it as is. The CUDA toolkit's `nvdisasm` reads raw
  machine code with `-b SMxx` (the Mac's NVK dumps were read with `nvdisasm -b SM120`): try it on the blob at offsets
  where the code could start, and diff the blobs of the bare, pixel and sample pipelines, which differ only around the
  interlock. Cache data of the same pipeline twice should be the same apart from a header.
- **VK_KHR_pipeline_binary**, where the driver offers it: the pipeline's binary keys and data, another container of the
  same code (check whether the driver offers the extension).
- **OpenGL's program binary**: a GL program with GL_ARB_fragment_shader_interlock (the same GLSL), its
  glGetProgramBinary blob; NVIDIA's GL binary has been seen to carry the machine code, which `nvdisasm -b SMxx` may read
  once its offset is found. Not written here (a GL harness on Windows); the Vulkan blobs first.
- **The driver's shader disk cache** (`%LOCALAPPDATA%\NVIDIA\GLCache` and `DXCache`): the same code, keyed by hashes;
  the files written right after a run are the ones to look at.
- **Nsight Graphics**: the public release does not show SASS (the shader profiler's SASS view is the Pro edition, under
  NDA); it shows the pipeline's statistics and timings, which help with item 3 only. Nsight Compute reads CUDA kernels,
  not fragment shaders.
- **What Mesa's nouveau already knows**: NAK's own encoding of the interlock-related instructions and the 3D class
  headers in the Mesa tree (clb197.h); the plan rounds' probe patch (tools/vk-interlock/interlock-probe.patch, not to be
  built or run again on the Mac) is the list of what was tried there.

## What then (not this round)

If the driver's interlock is the quad-granular ticket plus something the hardware gives that the Mac's probe did not
find (a release, a batch size, a different control value), the NVK side is NVK and NAK code (src/nouveau): Isaac
decides whether and how it is written, given Mesa's AGENTS.md. The plugin's half (the [[raster_order_group(n)]]
lowering on both roads, the encoder's barriers) is described in plan2-progress.md A4 and waits on it;
areRasterOrderGroupsSupported stays NO until a card test proves an exact order.
