/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

#pragma once

// The name of NVRM's UVM service and its entry point (nvrm_uvm.cpp), for code that does not need the RM types of the
// table itself (nvrm_uvm_abi.h).
#define NVRM_UVM_FN_OPS "nvUvmOps"

#ifdef __cplusplus
struct NVRMUvmOps;
extern "C" IOReturn nvrm_uvm_ops(struct NVRMUvmOps *t);
#endif
