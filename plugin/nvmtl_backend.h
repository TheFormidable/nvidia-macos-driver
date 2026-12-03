/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Backend selection (xnu-nvg Stage 145). The Vulkan driver under the Metal device is chosen once per process:
 *
 *   NVMTL_BACKEND unset or "nvk"       the default chain (NVK for NVIDIA; the Khronos loader if it cannot be opened)
 *   NVMTL_BACKEND=nvidia-proprietary   NVIDIA's own Vulkan driver and shader compiler, hosted in this process by
 *                                      xnu-nvg's libnvg_vulkan.dylib (NVMTL_ICD_LIB). Shaders go AIR -> SPIR-V (the
 *                                      existing translator, provisional until AIR -> NVVM) -> NVIDIA's compiler.
 *
 * The proprietary backend never falls back: when its library is missing, is not the xnu-nvg facade, cannot load the
 * vendor closure, or the device it reports is not NVIDIA's proprietary driver, the plugin makes no Vulkan device at
 * all. The Khronos loader, NVK (libvulkan_nouveau), NAK and the AIR -> NIR road are never opened in such a process,
 * and NVK's private hooks are never looked up. WindowServer never selects it. NVMTL_BACKEND_STRICT=1 additionally
 * makes a request for any other backend in the same process a refusal (MetalTest --require-nvidia-proprietary).
 *
 * nvmtl_backend_report_v1() is exported for test tools: a JSON record of what this process really used.
 */
#ifndef NVMTL_BACKEND_H
#define NVMTL_BACKEND_H
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { NVMTL_BACKEND_NVK = 0, NVMTL_BACKEND_NVIDIA_PROPRIETARY = 1, NVMTL_BACKEND_INVALID = -1 };

static inline int nvmtl_backend_kind(void)
{
    static int kind = -2;
    if (kind == -2) {
        const char *e = getenv("NVMTL_BACKEND");
        if (!e || !*e || !strcmp(e, "nvk")) kind = NVMTL_BACKEND_NVK;
        else if (!strcmp(e, "nvidia-proprietary")) kind = NVMTL_BACKEND_NVIDIA_PROPRIETARY;
        else kind = NVMTL_BACKEND_INVALID;   /* an unknown name is a refusal, never a silent default */
    }
    return kind;
}
static inline int nvmtl_backend_proprietary(void) { return nvmtl_backend_kind() == NVMTL_BACKEND_NVIDIA_PROPRIETARY; }
static inline int nvmtl_backend_strict(void)
{
    const char *e = getenv("NVMTL_BACKEND_STRICT");
    return e && e[0] == '1' && !e[1];
}

/* What the process really used, filled in by nvmtl_vk.c as it happens (never guessed afterwards). */
struct nvmtl_backend_state {
    int kind;                       /* the requested kind */
    int ready;                      /* 1: a Vulkan device exists on the requested backend */
    int refused;                    /* 1: the requested backend refused (no device was made) */
    char refusal[256];
    char icd_path[1024];
    char icd_identity[4096];        /* nvg_backend_identity_v1() of the facade */
    uint32_t driver_id, vendor_id, device_id, api_version;
    char driver_name[256], driver_info[256], device_name[256];
    uint8_t pipeline_cache_uuid[16], device_uuid[16], driver_uuid[16];
    char unsupported[512];          /* features this backend does not offer, and why (never dropped silently) */
    char owner_create_graphics[160], owner_create_compute[160], owner_queue_submit[160], owner_create_shader[160];
    atomic_uint_fast64_t spirv_modules;      /* VkShaderModules made from SPIR-V (the provisional route) */
    atomic_uint_fast64_t nir_requests;       /* AIR -> NIR requests: must stay 0 on the proprietary backend */
    atomic_uint_fast64_t sass_requests;      /* NVK SASS dispatches asked for (refused on the proprietary backend) */
    atomic_uint_fast64_t loader_fallbacks;   /* Khronos loader opened instead of the ICD (never on proprietary) */
    atomic_uint_fast64_t graphics_pipelines; /* VkPipelines the NVIDIA driver made (vkCreateGraphicsPipelines successes) */
    atomic_uint_fast64_t compute_pipelines;
    atomic_uint_fast64_t pipeline_failures;  /* vkCreate*Pipelines that returned an error */
    atomic_uint_fast64_t non_spirv_stages;   /* stages offered with neither a counted module nor inline SPIR-V: refused */
    atomic_uint_fast64_t queue_submits;      /* vkQueueSubmit / vkQueueSubmit2 calls that returned VK_SUCCESS */
    atomic_uint_fast64_t submit_failures;    /* vkQueueSubmit that returned an error (logged with its VkResult) */
    atomic_uint_fast64_t device_lost;        /* VK_ERROR_DEVICE_LOST from submit or a wait: never silently recovered */
};
extern struct nvmtl_backend_state nvmtl_backend;
#endif
