#!/usr/bin/env python3
# NullMoth NVIDIA driver for macOS
# Copyright (c) 2026 NullMoth Systems.
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""Writes kexts/NVRM/nvrm_uvm_ops_list.h from NVIDIA's kernel-open/common/inc/rm-gpu-ops.h.

The list names the RM GPU operations that NVRM offers to the separate UVM kext (nvrm_uvm_abi.h), with each one's
parameters exactly as NVIDIA declares them, minus the leading nvidia_stack_t. Only the operations in OFFERED are listed.
Version 2 adds the fault-buffer, access-counter, NVLink-info, PMA-eviction and error-report operations, which NVRM can
serve now that it routes the GPU interrupt to the UVM kext (nvrm_uvm.cpp). Version 3 adds the access-bits buffer:
nvidia-uvm allocates it when it adds an Ada, Hopper, Blackwell or Rubin GPU (uvm_gpu.c parent_gpu_init_access_bits),
so REGISTER_GPU needs it. Still not offered: confidential computing (ccsl_*: no CC on this platform) and the SR-IOV
paging channels (no vGPU); the UVM kext answers NV_ERR_NOT_SUPPORTED for them.

  gen_nvrm_uvm_ops.py <open-gpu-kernel-modules tree> [--check]

--check compares the written header with what the tree gives and exits 1 if they differ.
"""
import pathlib
import re
import sys

# The operations a UVM device needs to register a GPU, build its VA space and channels, and map external allocations.
OFFERED = [
    'create_session', 'destroy_session', 'device_create', 'device_destroy', 'is_tdisp_enabled',
    'address_space_create', 'dup_address_space', 'address_space_destroy',
    'memory_alloc_fb', 'memory_alloc_sys', 'memory_free', 'memory_cpu_map', 'memory_cpu_ummap',
    'pma_alloc_pages', 'pma_free_pages', 'pma_pin_pages', 'get_pma_object',
    'get_p2p_caps', 'tsg_allocate', 'tsg_destroy', 'channel_allocate', 'channel_destroy',
    'query_caps', 'query_ces_caps', 'get_gpu_info', 'dup_allocation', 'dup_memory', 'free_duped_handle',
    'get_fb_info', 'get_ecc_info', 'set_page_directory', 'unset_page_directory',
    'get_external_alloc_ptes', 'get_external_alloc_phys_addrs',
    'retain_channel', 'bind_channel_resources', 'release_channel', 'stop_channel', 'get_channel_resource_ptes',
    # version 2
    'pma_register_callbacks', 'pma_unregister_callbacks', 'service_device_interrupts_rm',
    'own_page_fault_intr', 'init_fault_info', 'destroy_fault_info', 'get_non_replayable_faults',
    'flush_replayable_fault_buffer', 'toggle_prefetch_faults', 'has_pending_non_replayable_faults',
    'init_access_cntr_info', 'destroy_access_cntr_info', 'enable_access_cntr', 'disable_access_cntr',
    'get_nvlink_info', 'p2p_object_create', 'p2p_object_destroy',
    'report_non_replayable_fault', 'report_fatal_error',
    # version 3
    'access_bits_buffer_alloc', 'access_bits_buffer_free', 'access_bits_dump',
]

# Operations UVM calls with interrupts off (under its interrupts_lock spin lock): their entries do not take NVRM's sleep
# gate, which may block. RM wrote them for its interrupt path (Linux calls them with the ISR's preallocated stack): they
# read the fault shadow buffer and take no RM lock. UVM stops calling them before NVRM suspends (its suspend event).
ISR_OPS = {'has_pending_non_replayable_faults'}

# The operations that take a handle of a user's RM client. NVRM checks that the client belongs to the process that asks
# before it runs them (upstream UVM leaves its rmCtrlFd unchecked, NVIDIA bug 1624521).
USER_CLIENT = {'get_gpu_info': 'client info', 'dup_address_space': 1, 'dup_memory': 1, 'retain_channel': 1}

HEADER = '''/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Written by tools/gen_nvrm_uvm_ops.py from NVIDIA's kernel-open/common/inc/rm-gpu-ops.h (MIT) of %s; do not edit.
 * NVRM_UVM_OP(name, return type, (parameters), (arguments)): the RM GPU operation rm_gpu_ops_<name> without its stack
 * argument. NVRM_UVM_USER_OP is the same for an operation that names a user's RM client; its table entry takes the
 * calling process's pid first (nvrm_uvm_abi.h). NVRM_UVM_ISR_OP is an operation UVM calls with interrupts off: its
 * entry does not take NVRM's sleep gate.
 * No include guard: the list is meant to be included once for each NVRM_UVM_OP definition.
 */

'''


def prototypes(text):
    out = {}
    for m in re.finditer(r'(NV_STATUS|void)\s+NV_API_CALL\s+rm_gpu_ops_(\w+)\s*\(([^;]*?)\)\s*;', text, re.S):
        ret, name, params = m.group(1), m.group(2), ' '.join(m.group(3).split())
        parts = [p.strip() for p in params.split(',')]
        if not parts or not parts[0].startswith('nvidia_stack_t'):
            raise SystemExit(f'STOP: rm_gpu_ops_{name} does not start with nvidia_stack_t')
        out[name] = (ret, parts[1:])
    return out


def strip_name(p):
    # "const NvProcessorUuid *pUuid" -> "const NvProcessorUuid *"; a parameter without a name is kept as is
    m = re.match(r'^(.*?[\s\*])([A-Za-z_]\w*)$', p)
    if m and m.group(2) not in ('NvBool', 'NvU32', 'NvU64', 'NvHandle', 'NvLength', 'long', 'int') and not m.group(1).strip() in ('', 'const', 'unsigned'):
        return m.group(1).rstrip()
    return p


def render(tree):
    text = (tree / 'kernel-open/common/inc/rm-gpu-ops.h').read_text()
    protos = prototypes(text)
    missing = [n for n in OFFERED if n not in protos]
    if missing:
        raise SystemExit('STOP: not in this rm-gpu-ops.h: ' + ' '.join(missing))
    version = tree.name.replace('open-gpu-kernel-modules-', '').replace('ogkm-', '')
    lines = [HEADER % version]
    for n in OFFERED:
        ret, params = protos[n]
        types = [strip_name(p) for p in params]
        decl = ', '.join(f'{t} a{i}' if not t.endswith('*') else f'{t}a{i}' for i, t in enumerate(types))
        args = ', '.join(f'a{i}' for i in range(len(types)))
        macro = 'NVRM_UVM_USER_OP' if n in USER_CLIENT else 'NVRM_UVM_ISR_OP' if n in ISR_OPS else 'NVRM_UVM_OP'
        lines.append(f'{macro}({n}, {ret}, ({decl}), ({args}))')
    return '\n'.join(lines) + '\n'


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    tree = pathlib.Path(sys.argv[1])
    out = pathlib.Path(__file__).resolve().parent.parent / 'kexts/NVRM/nvrm_uvm_ops_list.h'
    text = render(tree)
    if '--check' in sys.argv[2:]:
        if out.read_text() != text:
            print(f'FAIL: {out} is not what {tree} gives; run tools/gen_nvrm_uvm_ops.py')
            return 1
        print('PASS: nvrm_uvm_ops_list.h matches rm-gpu-ops.h')
        return 0
    out.write_text(text)
    print(f'wrote {out} ({len(OFFERED)} operations)')
    return 0


if __name__ == '__main__':
    sys.exit(main())
