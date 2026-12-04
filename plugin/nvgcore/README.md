# nvgcore: NVGMetal's capability rules and sparse page table

A copy of `metal/core/` of [xnu-nvg](https://github.com/TheFormidable/xnu-nvg) at commit 74ae842 (Apache-2.0; `nvg_sparse.c` and the header from PR #23 there): the
MTLPixelFormat table with the features the proprietary driver reported on the RTX 5050, and the rules that answer
UNSUPPORTED, with a reason, for what the GPU does not have. `plugin/nvmtl_nvg_core.h` uses them where Metal creates
textures and render encoders, and writes `nvg-core: UNSUPPORTED (SELECTOR): REASON` to the plugin's log (MetalTest
reads that line). `nvg_sparse.c` is the page table of sparse heaps: `plugin/nvmtl_nvg_sparse.h` turns
updateTextureMapping(s) into its tile and mip-tail binds.

Do not edit these files here: change them in xnu-nvg (where `metal/core/test_core.sh` tests them against the driver's
measured data) and copy them again. `tools/test_nvg_core_rules.c` checks the cases the plugin acts on, and
`tools/test_nvg_core_sparse.c` the sparse mapping as the plugin drives it.
