# NullMoth NVIDIA driver for macOS
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#
# Metal AIR to NIR (air_to_nir.c), a frontend to NIR beside spirv. Its sources are compiled into the Vulkan runtime
# (src/vulkan/runtime/meson.build, mesa-air-runtime.patch), which a Vulkan driver's library links whole: the exports
# are there with no line of the driver's own. build/build_nvk.sh copies this directory to src/compiler/air.
files_air_to_nir = files('air_to_nir.c', 'nvmtl_air_nir_abi.h')
