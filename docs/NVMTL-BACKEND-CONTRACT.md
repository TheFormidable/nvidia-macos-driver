# NVMTL backend contract (xnu-nvg Stage 145)

The Metal plugin (NVMTLDriver) chooses the Vulkan driver under its `MTLDevice` once per process.

| `NVMTL_BACKEND` | Vulkan driver | Shader route |
|---|---|---|
| unset, `nvk` | NVK (default chain, unchanged) | AIR -> NIR (NVK) or AIR -> SPIR-V -> NAK |
| `nvidia-proprietary` | NVIDIA's own Vulkan driver 620.70.06, hosted in-process by xnu-nvg's `libnvg_vulkan.dylib` (`NVMTL_ICD_LIB`) | AIR -> SPIR-V (existing translator, **provisional**) -> NVIDIA's compiler |
| anything else | none: refused, never a silent default | - |

## Guarantees of `nvidia-proprietary`

- No fallback. If the facade is missing, is not xnu-nvg's, cannot load the vendor closure, or reports a device that is not
  NVIDIA's proprietary driver (`VkPhysicalDeviceDriverProperties.driverID == 4`, vendor `0x10de`), no Vulkan device is
  made at all. The Khronos loader, NVK (`libvulkan_nouveau`), NAK and the AIR -> NIR road are never opened, and NVK's
  private hooks are never looked up.
- `NVMTL_BACKEND_STRICT=1` (set by MetalTest `--require-nvidia-proprietary`) also refuses any other backend request in
  the same process.
- WindowServer never selects it. It is opt-in per process.
- Every shader stage handed to NVIDIA's driver is SPIR-V; anything else is refused and counted (`non_spirv_stages`).
- Features NVIDIA's driver offers only with components outside the closure are not offered, and are named in
  `unsupported`: ray tracing (`VK_KHR_acceleration_structure`, `VK_KHR_ray_query`) and DLSS/MetalFX through NGX
  (`VK_NVX_binary_import`) need `libcuda.so.1`, which is not loaded (CUDA is outside this work).
- A storage buffer bound at an offset the device's descriptor alignment (16) cannot hold is read through its address
  (the address-lowered module, `nvmtl_align_guard_pick`), never through a null or dummy descriptor.

## `nvmtl_backend_report_v1()`

Exported by the plugin: a JSON record of what the process really used, filled in as it happens, never inferred:
`kind`, `ready`, `refused`/`refusal`, `icd_path`, facade `identity` (`nvg_backend_identity_v1`: manifest SHA-256, the
five ELF modules and their SHA-256, RM version, PCI id, `nvk:false`, `nak:false`, and `interpose` when a research
interposer is loaded), driver/device ids and UUIDs, the owner image of the entry points, `shader_route`, `unsupported`,
and counters: `spirv_modules`, `graphics_pipelines`, `compute_pipelines`, `pipeline_failures`, `non_spirv_stages`,
`queue_submits`, `submit_failures`, `device_lost`, `nir_requests`, `sass_requests`, `loader_fallbacks`
(the last three must stay 0).

The plugin log carries one line per compiled function:
`backend nvidia-proprietary: kernel K: SPIR-V (provisional) -> NVIDIA compiler (N B, T ms)`,
`... pipeline V / F: SPIR-V (provisional) -> NVIDIA compiler (N+M B)` and
`... function F linked into K: SPIR-V (provisional) -> NVIDIA compiler`.
MetalTest reads these to prove each test's route.

## Replacing SPIR-V with NVVM

Only the compile step changes: AIR -> NVVM (graphics) -> NVIDIA's compiler replaces AIR -> SPIR-V. Resources, memory,
synchronisation, presentation and submission stay as they are. The NVVM thread's ABI is the plugin's binding layout
(u64 address table at set 0 binding 640, 48-byte push constants, textures 32+n, storage textures 480+n, samplers
160+n). Until it is integrated, `shader_route` stays `air-spirv-nvidia (provisional)` and MetalTest reports
`nvvm_route: UNAVAILABLE`.

## Diagnostics

`NVMTL_BACKEND_DIAG=1` (device-creation bisection by extension/feature), `NVMTL_BACKEND_SPV_DUMP=/dir` (every SPIR-V
module given to NVIDIA's compiler).
