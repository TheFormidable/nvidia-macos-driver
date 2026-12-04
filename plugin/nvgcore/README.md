# nvgcore: NVGMetal's capability rules

A copy of `metal/core/` of [xnu-nvg](https://github.com/TheFormidable/xnu-nvg) at commit 6a03d0d (Apache-2.0): the
MTLPixelFormat table with the features the proprietary driver reported on the RTX 5050, and the rules that answer
UNSUPPORTED, with a reason, for what the GPU does not have. `plugin/nvmtl_nvg_core.h` uses them where Metal creates
textures and render encoders, and writes `nvg-core: UNSUPPORTED (SELECTOR): REASON` to the plugin's log (MetalTest
reads that line).

Do not edit these files here: change them in xnu-nvg (where `metal/core/test_core.sh` tests them against the driver's
measured data) and copy them again. `tools/test_nvg_core_rules.c` checks the cases the plugin acts on.
