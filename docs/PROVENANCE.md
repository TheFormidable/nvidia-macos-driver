# Provenance of what ships

What each part of the driver package came from, under which licence, and what has to change before release. The rule is
plain: nothing here may come from taking apart a closed binary, and everything that is somebody else's keeps its licence
and credit. `NOTICE` is the short form that ships; the texts are in `licenses/`.

This audit was made by the original project ([NullMoth](https://github.com/nullmoth/nvidia-macos-driver)) for its 2.9
and is kept by this fork; it describes the fork's release 2 (3.0.20). A count or a check that was made for 2.9 only
says so.

## 1. Written here (PolyForm Noncommercial 1.0.0, `LICENSE`)

NullMoth's own code: the kexts' glue and policy (`kexts/NVRM`, `NVRMFB`, `NVRMAGDC`, `NMIntelFB`, `NMHDA`, `NMDRM`,
`NVPrimarySelector`), the Metal plugin (`plugin/`), the installers (`package/`), the build scripts and the tests, with
this fork's changes to them since 2.9. Not every one of these files carries an SPDX line (the shell scripts of `package/`
carry none, in 2.9 as in 3.0.20); `README.md` gives `LICENSE` for `plugin/`, `kexts/`, `build/` and `package/` as a whole.
The 107 files checked for 2.9 name PolyForm-Noncommercial-1.0.0 and nothing else; none contains GPL text. In 3.0.20,
261 tracked files carry the PolyForm SPDX line (129 in 2.9).

The sources of the kits for macOS 10.7 to 14 are NullMoth's too. They come from the original's 3.0 and 3.1, were merged
here in 3.0.18 (`build/legacy/`, `package/legacy/`, `gl/`, `kexts/compat/nm_era.h`, `kexts/NVRM/accel/nvres_fields.h`,
`plugin/nvmtl_avail.h`), and 3.0.19 built the 13 kits from this tree with Apple's SDK and Kernel Debug Kit of each
release. In `build/legacy/`, `package/legacy/`, `gl/` and `kexts/compat/` 99 files carry a licence line, all PolyForm-Noncommercial-1.0.0 (95 era headers in
`build/legacy/era-headers`, four files of `gl/`); the others carry none. Two files came with them into trees under
another licence: `nvk/nvk-legacy-floor.patch` (a change to Mesa, MIT like the rest of `nvk/`) and
`vendor/nvenc/src/nv_floor.h` (in the MIT `vendor/nvenc`; `vendor/nvenc/SOURCE` does not list it yet). The era
headers, `nvres_fields.h` and parts of `gl/` hold data read from Apple's binaries (item P5); what the kits carry of the
licence texts is item P11.

Written for this fork: `package/pick_kit.sh` (3.0.19) and the signing tools of the optional AMFI route,
`tools/make_amfi_anchor.sh`, `tools/sign_graphics.sh` and `tools/stage_signed_graphics.py` (PR #28). None of the four
carries a licence line, and `README.md`'s licence list does not name `tools/`. The signing tools hold nothing of
AMFIAnchor and no key or certificate: `make_amfi_anchor.sh` runs AMFIAnchor's own `tools/make_injector.py` from a
clone the operator passes (`--amfianchor`), refuses a key folder inside a git working tree, and writes the keys and the
generated anchor kext to a folder the operator controls (default `~/nullmoth-signing`).

Not copied from the PolyForm-licensed `mickys/nvidia-macos-driver`: `NOTICE` records the three places where an idea came from
that project (EDID override files, the shared VRAM import cache, the browser surface default), each implemented
independently. In this tree the name occurs only in the MIT `mickys/nvenc` import and in the credit lines of `NOTICE`,
`CHANGELOG.md`, `docs/HOW-IT-WORKS.md` and this page; code written from ideas in that project was not compared line by line against its
source, which this audit could not fetch, so the owner's statement that none was copied is what stands.

## 2. Taken from other projects, with their licence

| Part | From | Licence | Where recorded |
|---|---|---|---|
| Kernel driver core (RM, display engine, user-mode interface headers) | NVIDIA open-gpu-kernel-modules 620.70.06 | MIT (GPL-2.0 alternative not used) | `NOTICE`, `licenses/NVIDIA-open-gpu-kernel-modules-COPYING.txt` |
| Display-engine 3D shaders `kexts/NVRM/nvkms_shaders.cpp` | `src/nvidia-modeset/src/shaders/g_*_shaders` of the same tree, xz-compressed unchanged | MIT | file header (was labelled as NullMoth's: corrected) |
| `nvidia-modeset-os-interface.h` (two copies) | the same tree | MIT, NVIDIA copyright | file header (SPDX said PolyForm: corrected) |
| Vulkan driver NVK and the NAK compiler | Mesa commit `90a959eb` (26.3.0-rc3) plus `nvk/*.patch` | MIT, except seven files the patches add, which are NullMoth's own under PolyForm Noncommercial 1.0.0 (nothing of Mesa is relicensed): `nvkmd/nvrm/nvrm_evwait.h`, `nvrm_fence_abi.h`, `nvrm_chan_note_abi.h`, `nvrm_boost_policy_abi.h` and `nvrm_gpu_capabilities_abi.h`, copies of the `kexts/NVRM` headers for the interface between NVK and the kernel extension (`nvrm_evwait.h` also holds the event-wait policy), and `src/compiler/air/air_to_nir.c` with `nvmtl_air_nir_abi.h`, copied from `nvk/air`: the AIR-to-NIR frontend, written for this tree. Its design follows Stela (an AIR-to-NIR compiler, GPL-2.0-or-later, read from its tree of 2026-11-22); no code of Stela is used (`docs/AIR-TO-NIR.md`) | `NOTICE`, `licenses/Mesa-license.rst`, `LICENSE` |
| Rust crates NAK builds from (proc-macro2, quote, syn, paste and similar, fetched by Mesa's meson wraps) | crates.io | MIT and/or Apache-2.0 | stays with Mesa's tree; see item P8 |
| Vulkan loader `Library/NullMoth/vulkan/libvulkan.1.dylib` | Khronos Vulkan-Loader v1.4.367 (commit `aa6dee83`), built unmodified from source by `build/build_vulkan_loader.sh` against Vulkan-Headers v1.4.367 | Apache-2.0 | `NOTICE`, `licenses/Vulkan-Loader-LICENSE.txt` (also staged beside the library) |
| Shader translator | `steelbrain/metal2vulkan` (Anees Iqbal) | LGPL-3.0-or-later | `NOTICE`, `translator/LICENSE`, `translator/COPYING` |
| The Rust crates linked into the translator | crates.io | MIT, Apache-2.0, Unlicense or MIT, Unicode-3.0 | `licenses/translator-rust-crates.txt` (new) |
| GSP firmware | NVIDIA 620.70.06 driver package, unmodified | NVIDIA "License For Customer Use of NVIDIA Software" | `licenses/NVIDIA-firmware-LICENCE.txt`; fetched on the user's Mac, see P1 (resolved) |
| Intel display firmware (optional, hybrid laptops) | Intel via linux-firmware at commit a42217fc, unmodified, fetched on the user's Mac by `package/dmc_fetch.sh` | Intel i915 firmware licence (binary redistribution unmodified; no reverse engineering) | `licenses/Intel-i915-firmware-LICENSE.txt` |
| Video encoders and decoders `vendor/nvenc` | `mickys/nvenc` 0.9.5, commit `1e91845` | MIT | `vendor/nvenc/SOURCE`, `licenses/mickys-nvenc-LICENSE.txt` |
| Headers `libnvencvt` is built against (fetched, not shipped) | NVIDIA open-gpu-kernel-modules 610.57.04, open-gpu-doc `9fdf5c4` (classes/video), WebKit `CMBaseObjectSPI.h` and `VTVideoDecoderSPI.h` | MIT, MIT, BSD | `vendor/nvenc/SOURCE`; `build/build_nvencvt.sh` compares what the library uses of the first with the 620.70.06 tree of the kernel module (`tools/nvencvt_header_abi.py`) when that tree is on the build Mac, and otherwise says that it skipped the comparison |
| Firmware-framebuffer mapping and checks `NMGopFB` | `PrimeBridge` (myvoow), `BootFramebuffer.cpp` method | MIT | `NOTICE`, `licenses/PrimeBridge-LICENSE.txt` |
| Hybrid-laptop resume, Type-C flow and C20 tables `NMIntelFB` | Linux kernel i915/xe display driver (Intel Corporation), ported sequences and copied PLL tables | MIT | `NOTICE`, `licenses/Linux-i915-display-LICENSE.txt` |
| Panel brightness method `NMIntelFB` | `WhateverXe` (b00t0x), idea and register sequence; register layout from Linux i915/xe headers | BSD-3-Clause, MIT | `NOTICE`, `licenses/WhateverXe-LICENSE.txt` |
| HD Audio (NMXAudio, separate product) | FreeBSD `snd_hda` | BSD-2-Clause | `NOTICE`, `licenses/FreeBSD-snd_hda-LICENSE.txt` |
| Zstandard decoder in `dlss/zstd`, used by `nm_unzstd` | facebook/zstd 1.5.6 lib/common and lib/decompress, unmodified | BSD-3-Clause (the GPL alternative is not used) | `NOTICE`, `licenses/zstd-LICENSE.txt` (new) |
| BLAKE3 in `dlss/blake3`, used by `dlss_cache` | BLAKE3 1.8.2 as vendored by Mesa | CC0-1.0 (Apache-2.0 alternative not used) | `NOTICE`, `licenses/BLAKE3-LICENSE-CC0.txt` (new) |
| `air-runtime` in the plugin bundle | LLVM, Zstandard | Apache-2.0 with LLVM exception, BSD-3-Clause | `NOTICE` |
| `nvmtl-air-dis` in the plugin bundle | NullMoth (`plugin/air_dis.c`), uses `air-runtime` | NullMoth | — |
| Shader translator repairs in `translator/` (argument-buffer textures, sampler arrays, buffer-address lowering, helper inlining, WebGPU textures) | `HighDelay/nvidia-macos-driver-nvk`, a fork of this project: commits 41b06da3 (its `passes/stage_input` part), 53dfbae4 (its `wrapper/src/buffer_addresses.rs` part), 10cee03d, a40482e0, abf60a9a, ce3ca167, b2b4218b, d2df8bd4, 48a7431c (its tests only), 7118eee5, cc983eeb (its translator part), 4c657a6f, and the resolution lines of the merge d506f6cd; adapted to this tree's translator (`keep_on_storage_buffer`, the heap's texel bindings) | LGPL-3.0-or-later, the fork's `translator/LICENSE` | `NOTICE`, `translator/LICENSE`, each commit's `Ported-from` lines |
| Translator checks run on a Mac or through a built plugin (`tools/test_sampler_array_gpu.m`, `tools/test_integer_texture_handle_gpu.m`, `tools/test_webgpu_msaa_gpu.m`, `tools/fixtures/integer_texture_handle.metal`, `tools/fixtures/webgpu_msaa_resolve.metal`, `tools/translator_readback.py`, `tools/translator_readback.cpp`); not shipped | the same fork, commits b2b4218b, 7118eee5, abf60a9a, 050f1912, 5c5a936f, 48a7431c | PolyForm Noncommercial 1.0.0 (the fork's `LICENSE`) | each commit's `Ported-from` lines |
| Metal plugin fixes: Photo Booth's preview (`plugin/NVMTLPhotoBooth.m`), the surface drawable usage rule, the tiled image of shader-writable Managed surface wrappers and the tiled stand-ins in framebuffer-fetch passes, half-float mip filling, Unknown-usage storage views, the format query guard, A8 attachments (`plugin/nvmtl_a8_fetch.h`), the scheduled-present handler | the same fork, commits 7044b06b, b240c970, d32f88f1, 03f7ddd1, e126221b, written into this tree's `plugin/NVMTLDevice.m`, `NVMTLObjects.m`, `NVMTLObjects.h`, `NVMTLEventSync.m`, `nvmtl_vk.c`, `nvmtl_vk.h`; the Photo Booth opt-out is a settings-file switch here, and the tiled image sits behind its own switch; their host tests and Mac-only probes came along, adapted | PolyForm Noncommercial 1.0.0 | `NOTICE`, the two files' headers, each commit's `Ported-from` lines |
| Native Vulkan presentation runtime `tools/nvk-bridge` (`Library/GPUBundles/nvmtl/minecraft`) | the same fork's `nvk/native-macos`, commits d9dd1207, f396de6c, 6ca72cbf, 16607235, f10c4685, afb3c5d0, 85194bec, aac6d4ae, be75aa0a, 66b65b77; adapted: the window-system extensions of this tree's NVK are hidden from applications, `build.sh` replaces `build.py`, and the Wine frontend, the asynchronous present worker and the fork's small-BAR NVK patch are left out. Written for this tree, not taken from the fork: `present_newest.h` and the presentation thread of an IMMEDIATE swapchain in `bridge.mm` (3.0.9), with their fixture and test. Its `libnvk_renderer.dylib` is this package's NVK under another install name | PolyForm Noncommercial 1.0.0 (frontend); MIT (the NVK copy) | `NOTICE`, `LICENSE`, `licenses/Mesa-license.rst` |
| Native OpenGL: Zink (`Library/GPUBundles/nvmtl/zink/libnvk_zink.dylib`) | Mesa 26.3.0 (commit 0a6fa60a, pin `NM_PIN_ZINKMESA`) with `zink/mesa-zink-nvk.patch` | MIT | `NOTICE`, `licenses/Mesa-license.rst` |
| Native OpenGL: the frontend, the CGL adapter and `NVKZinkGLDriver.bundle` (`zink/`, `build/build_zink.sh`, `build/opengl_api.py`), and the installer's GPU-bundle lookup check `tools/gld_bundle_probe.c` | the same fork's `zink/`: commits eaf7d128, bdbed15c, 4872b8ce, 3e28b36e (contributed to that fork under MIT) and the merge 0757ff18 that took them in, then fe3d6bc0, f2d11c69, d4165ff7, cde551a5, c6021b6f, bdce1a8d, a74bafaf, a1c7fa3c, a1811409, 6d4bbb5a, 5c23543d, 53d20059, 35b67301; adapted: the adapter is opened at run time and a process whose Zink cannot start keeps Apple's OpenGL. Written here: the dispatch generator `build/generate_cgl_dispatch.py` (it reads only the SDK's `CGLContext.h`, `gliDispatch.h`, `CGLMacro.h` and GL headers; the fork's generator is not taken) and the layout guard `zink/nvk_cgl_guard.h` | MIT, Copyright (c) 2026 Dino Zink contributors; this tree's changes under the same licence | `NOTICE`, `licenses/Dino-Zink-MIT.txt`, each commit's `Ported-from` lines |
| Native OpenGL's build helpers `build/prepare_zink.py` and `build/generate_gld_forward.py` | the same fork: commit eaf7d128 added them together with `build/build_zink.sh` | no licence line of its own, in the fork or here; the fork's `docs/ZINK-OPENGL.md` says of the contribution eaf7d128 is part of: "its original MIT attribution is retained" | `NOTICE`, each commit's `Ported-from` lines |
| OpenGL registry data in the generated capability lists (`cgl_api.inc`) | Khronos OpenGL-Registry `gl.xml` as Mesa 26.3.0 ships it | Apache-2.0 | `NOTICE`, `licenses/Khronos-OpenGL-Registry-Apache-2.0.txt` |
| Zink's Vulkan driver (`nvmtl/zink/libnvk_zink_vulkan.dylib`, `libnvk_renderer.dylib`) | the `tools/nvk-bridge` frontend and its copy of this package's NVK, copied by `build/package_local.sh` | PolyForm Noncommercial 1.0.0; MIT | as the two rows above |
| Changes adapted from open pull requests to the original project (3.0.4, 3.0.5) | pull requests 573 and 575 to 580 by luckiest-luk (GL and ANGLE uniform promotion, address tables, the bounds check of textures over buffers, read-only blit sources, the deallocator of imported caller pages), 597 by Geek (the retry of a head that does not light at power-on, with its log lines), 487 by dreamelite96 (the family-VRAM import where a sandbox refuses /dev/null, the import cache's limit for 8 GB cards, and in the video library the sandboxed kernel connections, pictures kept after they are emitted and the VP9 and AV1 decoders' error counts) and 524 by emretascii (the translator's whole-object views and iOS Simulator fixtures, protected IOSurfaces, the one-time copy of read-only buffers and the submit-ahead; its commits signed "Antigravity (local port)"); adapted to this tree | PolyForm Noncommercial 1.0.0 in `plugin/`, `kexts/NVRMFB` and `tools/`; LGPL-3.0-or-later in `translator/`; MIT in `vendor/nvenc` | `NOTICE` (one entry per pull request, with the files), `CHANGELOG.md` 3.0.4 and 3.0.5, `vendor/nvenc/SOURCE` |
| What the kits for macOS 10.7 to 14 are built from (`build/legacy/userland`, `gl/mesa`) | the sources of the rows above, built for each release's floor: NVK with `nvk/nvk-legacy-floor.patch`, the translator, `libnvencvt`, the Khronos loader v1.4.367 (`build/legacy/userland/userland_floors.sh`), the Zstandard decoder `nm_unzstd`, and, where a kit has `opengl/`, the `gl/` engine with Mesa's OpenGL state tracker and Zink | as the rows above | `CHANGELOG.md` 3.0.18 and 3.0.19; item P11 |

Downloaded on the user's Mac, never shipped: NVIDIA's DLSS runtimes (SDK 310.9.16, from NVIDIA's GitHub), the NGX core
(one file from NVIDIA's Linux 620.70.06 package) and `libnvJitLink` (from NVIDIA's PyPI wheel). `package/dlss_fetch.sh` pins
each by SHA-256, asks before downloading, and installs them root-owned. They stay under NVIDIA's licences.

Used by the optional AMFI route, never shipped: AMFIAnchor (b00t0x, https://github.com/b00t0x/AMFIAnchor), which
OpenCore loads after Lilu, and the anchor kext its `make_injector.py` builds on the operator's Mac from the operator's
own public root certificate ([SIGNED-GRAPHICS-EXPERIMENT.md](SIGNED-GRAPHICS-EXPERIMENT.md)). Neither is in this tree
or in the package.

Downloaded on the building Mac, never shipped: the build tools of `./build.sh deps`. On an Intel Mac it builds them from
pinned sources in its working directory (ninja, CMake, OpenSSL, zstd, xz, CPython, pkgconf, SPIRV-Headers, SPIRV-Tools,
glslang, LLVM with clang, then the SPIRV-LLVM-Translator, and GNU Bison 3.8.2 from its release tarball checked by
SHA-256; `build/pins.sh`, `NM_PIN_TC*`); on Apple silicon it installs them as Homebrew formulas. On both it sets up a
Python environment and Rust (with bindgen and cbindgen) in the working directory. None of these tools reaches the
package: NVK's own build has LLVM and SPIRV-Tools turned off, and only the native `mesa_clc`, a program run during the
build, links them and the Translator. Bison turns Mesa's GLSL grammars into C while native OpenGL is built; those
parsers are compiled into Zink and carry Bison's parser skeleton, whose licence (GPL-3.0-or-later with a special
exception) lets a work that contains it be distributed under terms of its choice, as long as that work is not itself
a parser generator. Of the Rust toolchain itself, only
its standard library ends up in shipped files: rustc links it into the shader translator and into NVK's NAK compiler,
as into every Rust library (MIT or Apache-2.0). The crates those two link are in the table above.

No closed NVIDIA library is in the package. `libnvencvt` talks to the card through the RM interface of the open
modules and the open-gpu-doc class headers.

Carried in older packages and removed in 2.9. The release build starts each package from the previous one and replaces
what it rebuilds, so a file nothing rebuilds rides along; an audit of the source tree alone does not see it. Two such
files were not ours to ship:

* `Library/GPUBundles/nvmtl/air-opt`, Apple's Metal toolchain program (2.0.3 to 2.8.1). Replaced by `nvmtl-air-dis`.
* `Library/GPUBundles/NVIDIAShared.bundle` (to 2.8.1): `libnvidia-ptxjitcompiler.so.610.57.04` and
  `libnvidia-nvvm.nocanary.so`, NVIDIA's closed compiler libraries from its Linux driver, the second one altered, with
  the host program that loaded them. The plugin reached them only with the developer switch `NVMTL_VENDOR_COMPILER`.
  2.9 does not carry the bundle; `install.sh` removes an installed copy; `check_package.sh` refuses the bundle and any
  ELF file anywhere in the tree.

Carried and still shipped, built outside this tree: NullMoth's own hardware video libraries in the plugin bundle
(`libnvdec_h264.dylib`, `libnvdec_h264_t2d.dylib`, `libnvdec_hevc.dylib`, `libnvenc_h264*.dylib`, `libnvenc_hevc*.dylib`),
the Vulkan loader `nvmtl/libvulkan.1.4.362.dylib` (Khronos, Apache-2.0) and `nullmoth-runtime-check`. Their sources are
not in this repository, so no package of this fork rebuilds them: `./build.sh package` takes them, with the plugin
bundle's `Info.plist`, `air-runtime`, `nvk_icd.json` and `nvrm610.conf`, from the original's 2.9 release package it
starts from (`build/package_local.sh`). `Library/Extensions/NMXAudio.kext` (the HD Audio row above, in the original's
packages since 2.7) is in the same position: nothing in this tree builds it, and `install.sh` installs it on macOS 26
only when the package carries it. Section 2a says which card needs which of the nine
video libraries and what `libnvencvt` would have to learn before each can go.

## 2a. Hardware video: who serves what, by generation

Two providers register with VideoToolbox: NullMoth's own libraries (carried binaries, rating 1000) and `libnvencvt`
(`vendor/nvenc`, built from this tree, rating 1100). "auto" is what a user gets with nothing set; "opt-in" needs
`NVMTL_NVENCVT=1` (or a list of process names) in `nvrm610.conf`. A dash is a codec nobody serves in hardware.

| Generation (NVENC / NVDEC class) | H.264 decode | HEVC decode | VP9, AV1 decode | MPEG-1/2/4 decode | H.264 / HEVC encode | AV1 encode |
|---|---|---|---|---|---|---|
| Turing GTX 16, TU117 (b4b7 / c4b0) | own `_t2d`; nvencvt opt-in | own; nvencvt opt-in | VP9 nvencvt opt-in; no AV1 in hardware | nvencvt opt-in | own `_tu10x`; nvencvt opt-in | none in hardware |
| Turing TU116, TU10x: GTX 1660, RTX 20 (c4b7 / c4b0) | own `_t2d`; nvencvt opt-in (new) | own; nvencvt opt-in (new) | VP9 nvencvt opt-in (new) | nvencvt opt-in (new) | own `_tu10x` only | none in hardware |
| Ampere GA10x (c7b7 / c7b0) | own `_t2d`; nvencvt with `NVENCVT_AMPERE_ALL_DEC=1` | own; nvencvt with the same switch | nvencvt auto | nvencvt with the same switch | own `_ga10x`; nvencvt with `NVENCVT_AMPERE_ENC=1`, untried | none in hardware |
| Ada (c9b7 / c9b0) | nvencvt auto (own `_t2d` registers below it) | nvencvt auto (own below it) | nvencvt auto | nvencvt auto | nvencvt auto (own: none) | nvencvt auto |
| Blackwell (cfb7 / cfb0) | own `libnvdec_h264`; nvencvt auto in the decode service once its self-test has passed on the card, opt-in in other processes behind the same test (added in 2.9; no self-test result is recorded in this tree, this fork's RTX 5050 included) | own only | - | - | own `libnvenc_h264`, `libnvenc_hevc` only | - |

What each carried library is still needed for, and what is missing before `libnvencvt` can replace it:

* `libnvdec_h264.dylib`: Blackwell H.264 decode, in app processes and wherever `libnvencvt`'s self-test has not
  passed. The classes, the plane layout and the picture setup are public; no public header lists class 0xcfb0's
  methods, so whether Ada's method list is enough is a question for the card, and the library now puts it to the card:
  before it registers anything on Blackwell it decodes two built-in test streams and compares every frame bit for bit
  (one line in the system log, `Blackwell H.264 decode self-test: PASS ...` or `FAIL at <step> ...`). With a pass the
  decode service (Safari, QuickTime, FaceTime) gets `libnvencvt`'s decoder by default; without one nothing changes.
  The carried library can go once that has held with real content and the app processes have been moved over as well.
* `libnvdec_h264_t2d.dylib`: H.264 decode on Turing and Ampere by default. `libnvencvt` decodes there only by switch:
  upstream ran its H.264 decoder on TU117 and Ada, not on GA10x.
* `libnvdec_hevc.dylib`: HEVC decode on Turing, Ampere and Blackwell. Blackwell is the hard one: `libnvencvt`'s HEVC
  decoder is written to Ada's method list (open-gpu-doc `clc9b0.h`), and open-gpu-doc has no header for 0xcfb0.
* `libnvenc_h264.dylib`, `libnvenc_hevc.dylib`: Blackwell encode. `nvenc_drv.h` lists no picture-setup magic for
  0xcfb7 and upstream has no setup for it.
* `libnvenc_h264_ga10x.dylib`, `libnvenc_hevc_ga10x.dylib`: Ampere encode (upstream's setups are Ada's and TU117's).
* `libnvenc_h264_tu10x.dylib`, `libnvenc_hevc_tu10x.dylib`: encode on TU10x and TU116 (class 0xc4b7; upstream has
  0xb4b7 only). TU117 alone could move to `libnvencvt`.

So none of the nine can leave the package yet. The one default that differs from 2.9 is the H.264 decoder of
Blackwell's decode service, and only in a process where the self-test has passed. Two facts for the owner's decision
on "our own libraries or `libnvencvt`":

1. `libnvencvt`'s encoders are not free of NVIDIA's closed driver either. Their per-picture control blocks
   (`vendor/nvenc/src/h264enctmpl.h`, `hevcenctmpl.h`, `av1enctmpl.h`) are byte tables upstream generated from traces
   of NVIDIA's Linux driver encoding on the same cards, and `enc.c` cites such traces for buffer sizes. Its licence is
   MIT and the method is observation of output, not disassembly, but it is the same kind of source as our own encoder
   libraries' templates. Its decoders are written to `nvdec_drv.h` and are the cleaner half.
2. The route with no observed bytes at all is to write the encoder control blocks field by field from `nvenc_drv.h`
   (MIT; it documents every field of the motion-estimation, mode-decision and rate-control structures) with values
   chosen and tuned here. That is new work that needs each generation's card to verify; it was not attempted blind.

The vendored library's own changes are listed in `vendor/nvenc/SOURCE`.

The test streams inside `libnvencvt` (`vendor/nvenc/src/h264kat_vectors.h`, 27 kB of H.264) are made here, by
`tools/gen_h264_kat.py`: ffmpeg's synthetic sources `testsrc2` and `gradients`, encoded with libx264, with the SEI
units (the encoder's banner and settings) and access unit delimiters removed. They hold no third-party picture or
sound and no text. The header records the command lines and the encoder version, and
`tools/test_h264_kat_vectors.py` rebuilds it and compares; the expected frame hashes are ffmpeg's decode of the same
bytes, so they do not depend on this library or on any NVIDIA software.

## 3. GPL and PolyForm in the dependency list

* The kexts link NVIDIA's open modules under their MIT licence. The GPL alternative of that dual licence is not taken, and
  no file in this tree is GPL.
* The translator is LGPL-3.0-or-later and is a separate dynamic library the plugin loads; its source and licence ship with
  the repository. Its crates are permissive.
* NMX (the original project's separate repository, not part of this fork; as recorded for 2.9): the NPU kext is GPL-2.0 by design and is its own product; xe, i915 and amdgpu are MIT; LinuxKPI
  and the FreeBSD layer are BSD. `xkpi/all-xe.sh` stops the build if a GPL file is left in the xe sources, and
  `tools/test_licence_audit.py` audits the licences; the build manifest records exact upstream commits so the GPL parts can
  be offered in source.
* `mickys/nvidia-macos-driver` (PolyForm Noncommercial) is not a source of any code here; see section 1.

## 4. Quarantined branch

`hwrt-28` holds four commits (hardware ray query, `--rtcore`, the `ttu` files) that were quarantined as vendor-derived. None
of them is an ancestor of `rel-29` or of this branch, none of their files exists in the tree (`nvk/hwrt/`, `ttu*`,
`dlss_fetch.sh --rtcore`), and the strings they introduced (`NVK_HWRT_QUERY`, `rtcore`, `libnvidia-rtcore`) occur nowhere.
The ray-query code in `nvk/nvk-macos.patch` is Mesa's own `nir_lower_ray_queries`. 2.9's hardware ray tracing is the
translator's own BVH path.

> Status (3.0.20): open, and not this fork's to settle. The paragraph above is release 2.9's text, and release 2.9's
> own tree, like this one, holds what it says is absent: `nvk/hwrt/` with the `ttu` files, whose patches
> `build/build_nvk.sh` applies, and the setting `NVK_HWRT_QUERY` in NVK and in the plugin's profile ([HWRT.md](HWRT.md)
> describes that work and how its layout rows were measured). Since 2.9 one file was added there:
> `nvk/hwrt/ttu-rq-split.patch` (3.0.18), the original's 3.1 change to `hwrt/ttu-rq.patch` (ray queries read a geometry
> entry as two 4-byte loads), kept as a patch of its own at the end of the 3.0 chain so that `ttu-rq.patch` stays 2.9's
> file. This fork makes no statement about how those files relate to `hwrt-28`: that is the original project's to say.

## 5. Items that must change or be decided

Severity is the legal exposure, not a code defect. Each names the evidence and the action.

> Status (2.9): resolved. The package no longer carries the firmware. `package/fw_fetch.sh` takes the four files from NVIDIA's own 620.70.06 Linux driver package (the .run that `dlss_fetch.sh` already pins), checks each against a SHA-256, and `install.sh` runs it before it changes anything; an earlier install that still matches is reused, and with no network and no earlier install the installer stops with the download address and changes nothing. Test: `tools/test_fw_fetch.py`. Since 3.0.18 (the original's 3.1) `fw_fetch.sh` first looks for that package, checked by its SHA-256, in Downloads, on the Desktop, in `/Users/Shared` and on a USB stick, and continues a download that stopped.

**P1. GSP firmware redistribution (decision for the owner, highest).** `licenses/NVIDIA-firmware-LICENCE.txt` is the licence
`linux-firmware` ships these files under. Its only redistribution grant (section 2.1.2) is "solely for use on operating
systems distributed under the terms of an OSI-approved open source license", binary unmodified, with the licence copied.
macOS is not such an operating system, so the package's right to carry the firmware is doubtful, and `NOTICE` says "the same
terms under which linux-firmware redistributes" without noting that limit. Options: (a) fetch the firmware on the user's Mac
at install time from NVIDIA's package or `linux-firmware`, pinned by SHA-256, exactly as `dlss_fetch.sh` does for DLSS; (b) ask NVIDIA for permission in writing; (c) keep shipping and accept the
risk. 2.9 took (a) (status above).

> Status (2.9): resolved. The relocation kinds and the instruction bits they patch are LLVM's public CUDA ELF definitions; the stub words come from NAK's own encoder source at patch time (`nvk/dlss/legal/nak_stub.py`); the trap is a NAK-encoded store to address 0 followed by EXIT. Sources, commands and tests: `nvk/dlss/legal/README.md`. Following the public definition also fixed the placement of kind 75 and added kind 58, which the older placement refused.

**P2. DLSS kernel-cache patcher cites `nvdisasm` output of NVIDIA's shipped DLSS kernels.** `nvk/dlss/patch_dlss_cache.py`
lines 243 and 425 state that the relocation kinds (56, 57, 75), the `CALL.ABS` operand layout and the two 128-bit words of the
`BPT.TRAP` / `EXIT` stub were measured by disassembling NVIDIA's cubins. The DLSS SDK licence and the CUDA EULA restrict
disassembly. What can be rebuilt from clean sources: the `EXIT` word's opcode (`0x94d`) is NAK's own (`sm70_encode.rs`,
`impl SM70Op for OpExit`; NAK is MIT and already in the build); NAK has no encoder for `BPT.TRAP`, so the trap can be replaced
by a NAK-encoded store to an unmapped address (a clean channel fault, which is what the stub is for); ELF relocation numbers
are in NVIDIA's public CUDA binary documentation. The `CALL.ABS` address-field layout is the part with no public source.
Action: generate the stub words from NAK at build time with a host test comparing them, and either find a public source for
the call-target layout or drop relocation handling for cubins that need it (the DLSS 4 transformer layers).

> Status (2.9): resolved. The comment now cites cubins compiled from our own PTX (`.nv.constant0` sizes, `nvk/dlss/legal/cubin_relocs.py`) and tinygrad's launcher (MIT).

**P3. `nvk-macos.patch` states cbuf0 offsets "measured by disassembling cubins" (line 13636, `nvk_cubin` launch).** The nvcc
constant-buffer layout (`0x358`, `0x37c`, `0x380`) is the same kind of fact as P2. Same decision. It is cross-checked against a
cubin NullMoth's own compiler produced, which is the clean source to cite instead.

> Status (2.9): resolved. The comment is a black-box description; `docs/RT-WORKING-SET-GATE.md` is the procedure to re-measure the figure. The knob stays.

**P4. `plugin/NVMTLDevice.m` line 735: `NVMTL_WS_RT_GATE_MB`** is documented as measured "in the disassembly of Cyberpunk 2077's
device set-up" (a game binary, not NVIDIA's; the game's licence forbids it). The knob is default off and holds one number
(the working-set figure the game compares against). Options: remove the knob and its comment; or keep the number and say only
that the game enables ray tracing above that working set, found by changing the reported figure and watching the result
(a black-box measurement). Not changed without a decision, because the Cyberpunk ray-tracing path depends on it.

**P5. Apple class layouts in `kexts/NVRM/accel/re`, `accel/iofam`, `kexts/NVRMAGDC/AppleGraphicsDeviceControl_re.h`.** Class sizes come
from the kernel's own OSMetaClass registry at run time; method names, parameter lists and vtable order come from the symbol
tables and vtables of Apple's kernel collection (`vtable.py`, noted in `IOAccelerator.h`). No Apple code is copied, but
reading Apple's binaries is outside what Apple's licence allows apart from interoperability rights. These layouts are what
lets a third-party accelerator be the class Apple's frameworks expect, so the practical choice is to keep them as
interoperability data and not publish more than the signatures. Listed so the owner knows.

Of the same kind, added with the kits for macOS 10.7 to 14 (merged in 3.0.18, built in 3.0.19):

* The era headers in `build/legacy/era-headers` (141 files for 10.10 to 10.14: 130 headers, ten JSON tables of the
  family's named slots and of the kernel classes under it, and a README). Their README says where they come from: `build/legacy/gen_era_headers.py` regenerates each class body from
  that release's IOAcceleratorFamily2 virtual tables (slot order, method names, which slots are pure) and the instance
  sizes its metaclasses register; most names of the pure slots are read from Apple's own graphics drivers of the
  release (GeForce, AMDRadeonX4000/X5000, AppleIntel*Graphics), which ship only in the full macOS installer; the
  declaration text is taken from the hand-written macOS 15 headers above; and a few one-line bodies that Apple's
  headers define inline (a field read or a constant) are reproduced from the copies in the family binary. In the
  README's words, "They hold no Apple binary." All five sets were made on 2026-11-25 with `gen_era_headers.py` as of
  2e4b9cc4, for the kits of 3.0.19. 95 of the headers carry the PolyForm-Noncommercial-1.0.0 line of the macOS 15
  headers they are written from; the other 35 and the JSON tables carry no licence line.
* `kexts/NVRM/accel/nvres_fields.h`: where the fields the driver reads sit in the family's resource object on each
  release, each value "read from the family's own code for that release".
* In `gl/`, the entry-point lists of `gl/names` and the engine contract `gl/engine/nm_gli.h`, which `gl/README.md`
  says were read from the binaries of each release.

No separate decision on these is recorded; they are listed so the owner knows.

**P6. The DLSS host runs NVIDIA's Linux libraries on macOS** (`plugin/dlss/elfhost.c`, `lnxlibc.c`, `nvmtl_dlss.c`). The ELF
loader is written from the ELF and System V ABI specifications; the libc shim, the NVML and Vulkan stand-ins and the facts in
`nvmtl_dlss.c` about what the NGX core asks for (for example that it opens its snippets through `/proc/self/fd/N`, and that it
refuses a ray-reconstruction feature whose denoise mode is Off) were learned by running the libraries and logging their calls
(`NVMTL_DLSS_TRACE`), not from their code. The libraries are the user's own pinned downloads. The licence of the NGX core
(NVIDIA's Linux driver licence) also says the software is for NVIDIA processors and must not be translated; running it as
is on an NVIDIA GPU under another operating system is the grey part. No action in code; recorded.

**P7. Stale notices (fixed here).** `NOTICE`, `README.md` and `docs/HOW-IT-WORKS.md` named NVIDIA 615.78.08 as the kernel and
firmware source; the kexts and the firmware directory are 620.70.06. The two NVIDIA header/shader files carried the wrong SPDX
label (PolyForm instead of MIT). The translator's crate licences and the Zstandard and BLAKE3 texts were missing from
`licenses/`.

> Status (2.9): resolved. `build/build_nvk.sh` writes the licence texts of the fetched crates (`build/gen_nvk_rust_crates.py`), stops if `licenses/nvk-rust-crates.txt` differs, and the file ships in `licenses/`.

**P8. Mesa's Rust crates.** NVK's binary contains NAK, which builds from crates fetched by Mesa's `subprojects/*.wrap`
(proc-macro2, quote, syn, unicode-ident, paste and others, all MIT and/or Apache-2.0). Their copyright and licence texts must
ship with the binary the way P7's translator list now does. Not generated here because the crate sources are fetched during the
Mesa build; `build/build_nvk.sh` is the place to write `licenses/nvk-rust-crates.txt` from `subprojects/packagecache`.

> Status (2.9): resolved. The fixture is compiled from `fixtures/shadow_pcf/shadow_pcf_gather_compare.metal`, written for the test; the game-derived file is removed.

**P9. Test fixture reduced from a game shader.** `translator/translator/tests/fixtures/civ6/gather_compare_depth_2d_offsets.ll`
is a 44-line reduction of one fragment shader of a commercial game (a four-tap shadow filter). It holds a standard technique
and generic names. Low exposure; rewrite it from a Metal source written for the purpose if the owner wants no game-derived
bytes in the repository (done).

**P10. GLEngine's private offsets in native OpenGL (kept by the owner).** `zink/nvk_cgl.c` and `zink/gld_bridge.c`
read and write through offsets inside GLEngine's private context data (0x8e0, 0x5b00, 0xb2c8, 0xb2d0, 0xc6a6, and +0x78,
+0x82, stride 0x1e90, +0x10 of the private context object) and call GLD entries with argument orders that no public
header gives. They are data recorded by the HighDelay/nvidia-macos-driver-nvk fork on macOS 15.8.1 (24H32) and 26.7.1
(25G241); that fork's own record of them (`docs/ZINK-SEQUOIA-ABI.json` there) compares routines of Apple's OpenGL
framework and GLEngine between the two builds, so they come from examining Apple's binaries, the same kind of source as
the class layouts of P5. No tool in this tree reads a framework binary, the shared cache or a kernel, and nothing does
so at run time: the fork's LLDB generator, `zink/gld_abi.h`, `zink/gld_trace.*` and its collection command are not
taken, and `zink/nvk_cgl_guard.h` checks at run time that the memory is shaped as recorded before any read or write. The
dispatch table itself comes from the SDK's public headers. The options were to keep the offsets as interoperability
data, as for P5, or to leave native OpenGL out of the package until they can be derived from a public source. The owner
chose on 2026-11-16 to keep them as interoperability data. 3.0.3 changed what the guard accepts, for the context seen
on this fork's RTX 5050 with macOS 26.7.3 (25G342), working from the guard's own refusal lines; what the adapter writes,
and when, is still what the source fork writes.

**P11. Licence texts on the path for macOS 10.7 to 14 (found in the 3.0.20 pass; nothing changed).** A kit archive
(`build/legacy/package_kits.sh`) carries `LICENSE`, `dlss/nm_unzstd.LICENSE` and, where the kit has a userland
payload, the Vulkan loader's licence (`userland/payload/Library/NullMoth/vulkan/LICENSE.txt`, `build/legacy/userland/stage_legacy.sh`).
It carries no `NOTICE` and none of the other texts of `licenses/` (Mesa for NVK and Zink, the translator's LGPL,
`libnvencvt`'s MIT), although it ships those parts. The package that holds the 13 kits has `NOTICE` and `licenses/`,
so the download carries them; but on macOS 10.7 to 14 `install.sh` hands over to the kit before the step that copies
`licenses/` to `/Library/NullMoth/licenses`, and `install-legacy.sh` installs no licence text beyond that loader licence in
the payload. For the owner:
put `NOTICE` and `licenses/` into each kit, or have the older-release path copy them too.

## 6. Reviewed, nothing to change

* `kexts/NVRM/accel/re/*.h` do not claim disassembly: they say sizes came from the registry (see P5).
* `translator/` mentions of "disassemble" are the SPIR-V text printer in its own tests.
* `vendor/nvenc` is MIT with credit; the build fetches only MIT/BSD headers. The test streams built into it are
  generated here from synthetic sources (end of section 2a).
* The firmware, the DLSS runtimes and the NGX core are never modified by the package.
* `dlss/zstd` and `dlss/blake3` are the upstream files without edits beyond those listed in their READMEs.
