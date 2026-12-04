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
struct nv_state_t;
extern "C" {
// callPlatformFunction(NVRM_UVM_FN_OPS) of the NVRM driving nv.
IOReturn nvrm_uvm_ops(struct NVRMUvmOps *t, struct nv_state_t *nv);
// NVRM::stop, before the adapter goes: the GPU is no longer offered to a UVM kext (whose stop came first).
void nvrm_uvm_gpu_stop(struct nv_state_t *nv);
// The interrupt thread, before rm_isr: the RM's MMU-fault copy and UVM's top half, only when a UVM kext registered its
// events. Answers the RM's own fault count; when rm_isr then asks for no bottom half, a non-zero count goes to
// nvrm_uvm_bh_unlocked (Linux's unlocked bottom half).
unsigned int nvrm_uvm_interrupt(struct nv_state_t *nv);
void nvrm_uvm_bh_unlocked(struct nv_state_t *nv);
// System sleep and wake: UVM's suspend before NVKMS and the RM go down, its resume once RM calls work again.
void nvrm_uvm_suspend(void);
void nvrm_uvm_resume(void);
}
#endif
