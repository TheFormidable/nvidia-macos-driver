#!/usr/bin/env python3
# NullMoth NVIDIA driver for macOS
# Copyright (c) 2026 NullMoth Systems.
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
"""test_nvrm_uvm_ops.py: the UVM table NVRM offers (kexts/NVRM/nvrm_uvm*.{h,cpp}) and the NVGUVM kext that uses it.

  - every operation in nvrm_uvm_ops_list.h is one of the generator's OFFERED, in its order, and nothing else;
  - every operation that names a user's RM client is a NVRM_UVM_USER_OP, has its client_of helper in nvrm_uvm.cpp, and
    is checked with rm_uvm_client_owned_by before NVIDIA's operation runs;
  - every operation runs inside the sleep gate, except the NVRM_UVM_ISR_OPs (gen.ISR_OPS), which UVM calls with interrupts
    off; the table is answered by NVRM.cpp with its GPU and nvrm_uvm.cpp is in the NVRM build;
  - version 2's interrupt and power routing: UVM's top half before rm_isr, its suspend before the sleep gate closes, its
    resume after it opens, the GPU leaving the list first in stop, and register_gpu refusing translated DMA and RTD3;
  - the RM patch that adds rm_uvm_client_owned_by is in the patch chain, and compares the client's ProcID;
  - NVGUVM never calls the RM itself (no rm_* or nvGpuOps* name; nvUvmInterface* only as nvguvm_interface.c defines it
    over the table), checks the table's version, RM version, every structure size and its PCI provider before it
    registers or hands the table to nvidia-uvm, starts nvidia-uvm only on a connection's open (never in start, so a
    process that never opens it starts nothing), stops it before letting the table go, passes each ioctl through only
    for the task that opened the connection and with a reference held, and imports no NVIDIA symbol.
With NVRM_OGKM=<open-gpu-kernel-modules 620.70.06 tree> it also regenerates the list and compares it (gen --check)."""
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NVRM = ROOT / 'kexts/NVRM'
fails = []


def check(cond, what):
    if not cond:
        fails.append(what)


sys.path.insert(0, str(ROOT / 'tools'))
import gen_nvrm_uvm_ops as gen  # noqa: E402

lst = (NVRM / 'nvrm_uvm_ops_list.h').read_text()
ops = re.findall(r'^(NVRM_UVM_(?:USER_|ISR_)?OP)\((\w+),', lst, re.M)
check([n for _, n in ops] == gen.OFFERED, 'nvrm_uvm_ops_list.h does not list exactly OFFERED, in order')
user = {n for m, n in ops if m == 'NVRM_UVM_USER_OP'}
check(user == set(gen.USER_CLIENT), f'user-client operations {sorted(user)} differ from USER_CLIENT')
isr = {n for m, n in ops if m == 'NVRM_UVM_ISR_OP'}
check(isr == set(gen.ISR_OPS), f'ISR operations {sorted(isr)} differ from ISR_OPS')
for banned in ('ccsl_encrypt', 'ccsl_context_init', 'paging_channel_allocate'):
    check(banned not in gen.OFFERED, f'{banned} is offered, but NVRM does not serve it')
# version 3: nvidia-uvm's add_gpu allocates the access-bits buffer on Ada and later (uvm_gpu.c)
for needed in ('access_bits_buffer_alloc', 'access_bits_buffer_free', 'access_bits_dump'):
    check(needed in gen.OFFERED, f'{needed} is not offered, but REGISTER_GPU needs it on Ada and later')
for needed in ('init_fault_info', 'own_page_fault_intr', 'get_nvlink_info', 'pma_register_callbacks',
               'has_pending_non_replayable_faults', 'report_fatal_error'):
    check(needed in gen.OFFERED, f'{needed} is not offered; UVM cannot register a GPU without it')

src = (NVRM / 'nvrm_uvm.cpp').read_text()
for n in sorted(user):
    check(f'nvrm_uvm_client_of_{n}(' in src, f'nvrm_uvm.cpp has no client_of helper for {n}')
user_macro = src[src.index('#define NVRM_UVM_USER_OP(name, ret, params, args)                     '):]
user_macro = user_macro[:user_macro.index('#include "nvrm_uvm_ops_list.h"')]
check(user_macro.index('rm_uvm_client_owned_by') < user_macro.index('return rm_gpu_ops_##name'),
      'a user-client operation runs before its client is checked')
op_macro = src[src.index('#define NVRM_UVM_OP(name, ret, params, args)                         '):]
op_macro = op_macro[:op_macro.index('#define NVRM_UVM_ISR_OP')]
check('NvXnuPmUse pmUse;' in op_macro and 'NvXnuPmUse pmUse;' in user_macro, 'not every operation takes the sleep gate')
isr_macro = src[src.index('#define NVRM_UVM_ISR_OP(name, ret, params, args)                     '):]
isr_macro = isr_macro[:isr_macro.index('#define NVRM_UVM_USER_OP')]
check('NvXnuPmUse' not in isr_macro, 'an ISR operation takes the sleep gate, which may block with interrupts off')
check('void NV_API_CALL nv_schedule_uvm_isr(nv_state_t *nv)' in src, 'nv_schedule_uvm_isr still reaches the stub')
reg = src[src.index('static NV_STATUS nvrm_uvm_register_gpu'):]
reg = reg[:reg.index('\n}\n')]
check('nvrm_dma_mode_of(nv) != 0' in reg and '"nvrtd3"' in reg and 'rm_set_external_kernel_client_count' in reg,
      'register_gpu does not refuse translated DMA and RTD3, or does not hold the GPU')
check('while (OSAddAtomic(0, &gEvInFlight) > 0)' in src, 'deregister_events does not wait for running events')
check('t->version != NVRM_UVM_ABI_VERSION' in src and 't->size != sizeof(*t)' in src,
      'nvrm_uvm_ops does not check the caller\'s version and size')

nvrm = (NVRM / 'NVRM.cpp').read_text()
check('fn->isEqualTo(NVRM_UVM_FN_OPS)' in nvrm and 'nvrm_uvm_ops((struct NVRMUvmOps *)p1, &fNv)' in nvrm,
      'NVRM::callPlatformFunction does not answer NVRM_UVM_FN_OPS with its GPU')
isr_fn = nvrm[nvrm.index('void NVRM::interruptOccurred'):]
isr_fn = isr_fn[:isr_fn.index('\n}\n')]
check(isr_fn.index('nvrm_uvm_interrupt(&fNv)') < isr_fn.index('rm_isr(NULL, &fNv'), 'UVM\'s top half does not run before rm_isr')
check('else if (uvmRmFaults) nvrm_uvm_bh_unlocked(&fNv)' in isr_fn, 'the RM\'s own faults get no unlocked bottom half')
sus = nvrm[nvrm.index('void NVRM::gpuSuspend()'):]
sus = sus[:sus.index('\n}\n')]
check(sus.index('nvrm_uvm_suspend()') < sus.index('nv_xnu_pm_close('), 'UVM suspends after the sleep gate closed')
res = nvrm[nvrm.index('void NVRM::gpuResume()'):]
res = res[:res.index('\n}\n')]
check(res.index('nv_xnu_pm_open()') < res.index('nvrm_uvm_resume()'), 'UVM resumes before RM calls are answered')
stop = nvrm[nvrm.index('void NVRM::stop(IOService *provider)'):]
check(stop.index('nvrm_uvm_gpu_stop(&fNv)') < stop.index('rm_disable_adapter'), 'the GPU leaves the UVM list too late')
check(re.search(r'CXX_SOURCES=\([^)]*nvrm_uvm\.cpp', (ROOT / 'build/build_nvrm.sh').read_text()) is not None,
      'nvrm_uvm.cpp is not in build_nvrm.sh')

patch = (NVRM / 'patches/621-uvm-client-owner.patch').read_text()
check('rm_uvm_client_owned_by' in patch and 'pClient->ProcID != pid' in patch and
      'NV_ERR_INSUFFICIENT_PERMISSIONS' in patch, 'the RM patch does not compare the client\'s ProcID')

NVG = ROOT / 'kexts/NVGUVM'
guvm = (NVG / 'NVGUVM.cpp').read_text()
iface = (NVG / 'nvguvm_interface.c').read_text()
bridge = (NVG / 'nvguvm_bridge.c').read_text()
nocomment = lambda t: re.sub(r'//.*', '', t)
code = nocomment(guvm)
check(re.search(r'\b(rm_\w+|nvGpuOps\w+|nvUvmInterface\w+)\s*\(', code) is None, 'NVGUVM.cpp calls the RM directly')
for name, text in (('nvguvm_interface.c', iface), ('nvguvm_bridge.c', bridge)):
    check(re.search(r'\b(rm_\w+|nvGpuOps\w+)\s*\(', nocomment(text)) is None, f'{name} calls the RM directly')
# every nvUvmInterface call into the RM goes through the table
abi = (NVRM / 'nvrm_uvm_abi.h').read_text()
fields = {n for _, n in ops} | set(re.findall(r'\(\s*\*\s*(\w+)\s*\)\s*\(', abi))
calls = set(re.findall(r'OPS->(\w+)\(', iface))
check(calls and calls <= fields, f'nvguvm_interface.c calls operations the table lacks: {sorted(calls - fields)}')
check('fOps.version = NVRM_UVM_ABI_VERSION' in guvm and 'NVRM_UVM_RM_VERSION' in guvm and
      'NVRM_UVM_TYPE_SIZES' in guvm, 'NVGUVM does not check the table before it starts')
start = code[code.index('bool NVGUVM::start'):code.index('void NVGUVM::stop')]
for later in ('nvguvm_ops = &fOps', 'registerService()'):
    check(start.index('NVRM_UVM_TYPE_SIZES') < start.index(later) and start.index('readPci(') < start.index(later),
          f'NVGUVM does {later} before its checks')
check('nvguvm_module_up' not in start and 'nvguvm_conn_open' not in start, 'NVGUVM starts nvidia-uvm in start')
stop = code[code.index('void NVGUVM::stop'):code.index('IOReturn NVGUVM::newUserClient')]
check(stop.index('nvguvm_module_down()') < stop.index('nvguvm_ops = NULL'), 'NVGUVM lets the table go before nvidia-uvm stops')
# nvidia-uvm's module init runs only from nvguvm_module_up, which runs only from a connection's open
bc = nocomment(bridge)
up = bc[bc.index('int nvguvm_module_up(void)\n{'):bc.index('void nvguvm_module_down(void)\n{')]
check(bc.count('lkc_module_init()') == 1 and 'lkc_module_init()' in up, 'lkc_module_init runs outside nvguvm_module_up')
check('nvguvm_module_up' not in code and
      re.search(r'nvguvm_conn_open\([^)]*\)\s*\{\s*int r = nvguvm_module_up\(\)', bridge) is not None,
      'nvidia-uvm starts somewhere other than the first open')
em = code[code.index('IOReturn NVGUVMUserClient::externalMethod'):]
check(em.index('current_task() != fTask') < em.index('nvguvm_conn_ioctl'), 'NVGUVM lets another task use a connection')
check(em.index('nvguvm_conn_get(c)') < em.index('nvguvm_conn_ioctl') < em.index('nvguvm_conn_put(c)'),
      'an ioctl runs without a reference on its connection')
check('IOLockLock(fLock)' in em[:em.index('nvguvm_conn_get(c)')], 'the connection is taken without the lock')
# the GPU BAR the framebuffer is mapped through: Linux counts 64-bit BARs as two
nvl = (NVG / 'lkc/include/nv-linux.h').read_text()
check('PCI_BASE_ADDRESS_MEM_TYPE_64) ? 2 : 1' in nvl, 'nv_bar_index_to_os_bar_index does not count 64-bit BARs as two')
build = (ROOT / 'build/build_nvguvm.sh').read_text()
check('STOP: NVGUVM imports NVIDIA' in build and 'uvm_port_check.sh' in build, 'build_nvguvm.sh does not link nvidia-uvm '
      'or does not refuse NVIDIA imports')

ogkm = os.environ.get('NVRM_OGKM')
if ogkm:
    r = subprocess.run([sys.executable, str(ROOT / 'tools/gen_nvrm_uvm_ops.py'), ogkm, '--check'],
                       capture_output=True, text=True)
    check(r.returncode == 0, r.stdout.strip() or r.stderr.strip())

if fails:
    for f in fails:
        print('FAIL:', f)
    sys.exit(1)
print(f'PASS: {len(ops)} UVM operations ({len(isr)} without the sleep gate), {len(user)} with a checked user client, '
      'interrupt and power routing in place; NVGUVM passes nvidia-uvm through, started on first open'
      + (' (list regenerated and equal)' if ogkm else ''))
