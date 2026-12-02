#!/usr/bin/env python3
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Holds the plugin's AIR-to-NIR road for compute and render pipelines (plugin/NVMTLAirNir.m, docs/AIR-TO-NIR.md phases 2
# and 3) to its contract, on the source: the switch is NVMTL_AIR_NIR read once and only through nvmtl_air_nir_switch; NVK's exports are
# looked up only when the plugin opened NVK directly, all five or none; newComputePipelineState asks the road first and
# makes the SPIR-V pipeline exactly as before whenever the road gave none, with the reason; the cache key carries the
# AIR, the entry, the constants, the threadgroup size and lengths, the flags and the identity of NVK and LLVM; a variant
# of a kernel on the road is a copy of its NIR; a stage-in kernel, whose AIR is the translator's rewrite, stays on SPIR-V; the
# frontend's text-IR parse changes nothing between setjmp and longjmp (it once freed its buffer twice on a refusal); a
# render pipeline asks the road first and takes the SPIR-V road unchanged otherwise, never with a stage the SPIR-V road
# rewrites, its stages translated with the device's robustness, ALIGN4 and their linked varyings, both roads linking
# by one remap, a fragment stage's resources in set 1. Phase 4 (round 5): newFunctionWithName: asks the frontend before
# the translator and keeps the translator for every function it does not take, off with NVMTL_AIR_NIR=0, an application
# profile or the check run (a development switch only); the SPIR-V is made on demand exactly as newFunctionWithName: made
# it, and every SPIR-V road reads it through nvmtl_function_spirv; every reader of the reflection takes the function's
# own (the frontend's when the translator was left out); a pixel-coordinate sampler's variant on the road carries the
# sampler's state, and its render stages never take the SPIR-V road.
# Each check is also run on a copy of the source with what it guards taken out, and must fail there. Then builds and runs
# tools/test_air_nir_plugin.c (the pure helpers, plugin/nvmtl_air_nir.h).
import pathlib, re, subprocess, sys, tempfile

root = pathlib.Path(__file__).resolve().parent.parent
rd = lambda p: (root / p).read_text()
src = {p: rd(p) for p in ("plugin/NVMTLAirNir.m", "plugin/nvmtl_vk.c", "plugin/NVMTLDevice.m", "plugin/NVMTLObjects.m",
                          "plugin/NVMTLLibraryLoad.m", "nvk/air/air_to_nir.c", "plugin/NVMTLEmbedded.m")}
fails = 0
def arm(what, ok):
    global fails
    print(('ok    ' if ok else 'FAIL  ') + what)
    if not ok: fails += 1

def body(text, head):
    i = text.find(head)
    if i < 0: return ''
    j = text.find('{', i + len(head) - 1 if head.endswith('{') else i); depth = 0
    for k in range(j, len(text)):
        if text[k] == '{': depth += 1
        elif text[k] == '}':
            depth -= 1
            if depth == 0: return text[j:k + 1]
    return ''

def strip_comments(t):
    t = re.sub(r'/\*.*?\*/', '', t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)

# --- the checks, each over a dict of sources ------------------------------------------------------------------------
def switch_once(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    on = body(an, 'static int nvmtl_air_nir_on(void)')
    reads = sum(len(re.findall(r'getenv\("NVMTL_AIR_NIR"\)', strip_comments(t))) for t in s.values())
    return ('dispatch_once' in on and 'getenv("NVMTL_AIR_NIR")' in on and 'nvmtl_air_nir_switch(e, me)' in on and reads == 1)

def exports_direct(s):
    vk = strip_comments(s["plugin/nvmtl_vk.c"])
    direct, loader = vk.find('nvlog("vk: driver opened directly'), vk.find('nvlog("vk: fell back to the loader')
    at = vk.find('dlsym(g_lib, "nvmtl_air_to_nir_v1")')
    five = all(f'dlsym(g_lib, "{n}")' in vk for n in ("nvmtl_air_to_nir_v1", "nvmtl_air_nir_free_v1", "nvmtl_air_nir_clone_v1",
                                                      "nvmtl_air_nir_serialize_v1", "nvmtl_air_nir_deserialize_v1"))
    none = re.search(r'if \(!pnvk_air_to_nir \|\| !pnvk_air_nir_free \|\| !pnvk_air_nir_clone \|\| !pnvk_air_nir_serialize \|\| '
                     r'!pnvk_air_nir_deserialize\)\s*pnvk_air_to_nir = NULL;', vk) is not None
    return 0 <= direct < at < loader and five and none and 'nvmtl_vk_vendor() == 0x10de' in vk[direct:at]

def fallback(s):
    dv = strip_comments(s["plugin/NVMTLDevice.m"])
    m = body(dv, '- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)err {')
    ask, spv = m.find('nvmtl_air_nir_wanted('), m.find('nvmtl_vk_compute_pipeline_create(f->_spirv.bytes, f->_spirv.length, &ps->_p)')
    road = m.find('? nvmtl_air_nir_pipeline(f, nil, &nirWhy) : nil;')
    if road < 0:   # round 24: the same ask, told whether a refusal was a void threadgroup argument with no length
        road = m.find('? nvmtl_air_nir_pipeline_ex(f, nil, &nirWhy, &tgUnsized) : nil;')
    els = m.find('} else {', road)
    note = m.find('nvmtl_air_nir_note(f, 0, NO, nirWhy,', spv)
    return 0 <= ask < road < els < spv < note

def reasons(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    mk = body(an, 'static NVMTLComputePipelineState *nvmtl_air_nir_make(')
    nils = [m.start() for m in re.finditer(r'return nil;', mk)]
    # every way out without a pipeline says why: the shader lookup sets *why itself, the others just before
    ok = bool(nils)
    for p in nils:
        before = mk[max(0, p - 250):p]
        # round 24: the shader lookup's refusal hands its flags out (NVMTL_AIR_NIR_RES_TG_UNSIZED) before it returns
        ok &= ('*why = ' in before) or before.rstrip().endswith('&memoKey, &hit)) ') or 'nvmtl_air_nir_shader(' in before[-200:] or \
              ('nvmtl_air_nir_shader(' in mk[max(0, p - 450):p] and '*refused_flags = res.resource_flags;' in before)
    sh = body(an, 'static int nvmtl_air_nir_shader(')
    rets = [m.start() for m in re.finditer(r'return -1;', sh)]
    ok &= bool(rets) and all('*why = ' in sh[max(0, p - 300):p] for p in rets)
    return ok

def cache_key(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    sh = body(an, 'static int nvmtl_air_nir_shader_with(')
    # round 13: the key and its JSON are made in nvmtl_air_nir_key_t (the warm-up records the JSON)
    ky = body(an, 'static void nvmtl_air_nir_key_t(')
    # round 9: the descriptor buffers the frontend is asked with (NVMTL_AIR_NIR_DESCRIPTORS) key the entry too
    keys = all(f'@"{k}"' in ky for k in ("abi", "entry", "constants", "threadgroup", "size", "flags", "ids", "samplers", "descriptors"))
    # round 30: by the road's own tag (nvmtl_roadcache_path_air), not the translator's
    path = ('nvmtl_roadcache_path_air(ad, tail, @"nir1")' in ky and 'nvmtl_air_state(f->_air)' in ky and
            'nvmtl_air_nir_key_t(f, tgLen, flags, local, varyings, stageKey, samplers, descriptors, path, memoKey, &tail);' in sh)
    ids = 'nvmtl_air_nir_image_uuid((const void *)pnvk_air_to_nir' in an and 'st.st_mtimespec' in an
    stored = re.search(r'if \(st == NVMTL_AIR_NIR_UNSUPPORTED \|\| st == NVMTL_AIR_NIR_BAD_AIR\) nvmtl_air_nir_store\(', sh) is not None
    return keys and path and ids and stored

def variants(s):
    vk = strip_comments(s["plugin/nvmtl_vk.c"])
    f = body(vk, 'static VkPipeline nvmtl_compute_variant(nvk_pipeline *p, const uint32_t l[3])')
    clone = 'pnvk_air_nir_clone(p->air_nir, l)' in f and 'if (ni.nir) pnvk_air_nir_free(ni.nir);' in f
    one = len(re.findall(r'nvmtl_create_compute_pipeline\(', f)) == 1
    early = 'if (!p->mod && !p->air_nir) return (VkPipeline)p->pipe;' in f
    destroy = body(vk, 'void nvmtl_vk_pipeline_destroy(nvk_pipeline *p)')
    failed = body(vk, 'static void nvmtl_failed_pipeline(nvk_pipeline *pipeline)')
    return clone and one and early and 'nvmtl_air_nir_release(p);' in destroy and 'nvmtl_air_nir_release(pipeline);' in failed

def rewrites_stay(s):
    ll = strip_comments(s["plugin/NVMTLLibraryLoad.m"])
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    return 'sf->_spirvOnly = YES;' in ll and 'if (f->_spirvOnly) {' in body(an, 'BOOL nvmtl_air_nir_wanted(')

# round 20: a mesh pipeline's lowered stages (the object and mesh kernels, the generated vertex function) are made as
# newFunctionWithName: makes a function, so they may take the road, their SPIR-V on demand (nvmtl_function_spirv)
def mesh_road(s):
    dv = strip_comments(s["plugin/NVMTLDevice.m"])
    f = body(dv, 'static NVMTLFunction *nvmtl_mesh_stage_function(')
    v = body(dv, '- (NVMTLRenderPipelineState *)nvmtlMeshVariant:')
    return ('f->_spirvOnly = NO; f->_meshText = YES;' in f and 'nvmtl_air_nir_lazy(f)' in f and '_spirvOnly = YES' not in v and
            v.count('nvmtl_mesh_stage_function(') == 3)

# round 11: a tile function's rewrite is a compute kernel's AIR, which may take the road; the attachments of the
# dispatch dispatchThreadsPerTile makes get storage twins whatever their usage (Metal asks only for render-target usage)
def tile_road(s):
    dv = strip_comments(s["plugin/NVMTLDevice.m"])
    f = body(dv, 'id nvmtl_tile_compute_pipeline(NVMTLRenderPipelineState *tp, uint32_t tw, uint32_t th, NSString **why) {')
    return 'v->_stage = @"kernel"; v->_spirvOnly = NO;' in f and '_spirvOnly = YES' not in f

# round 19: with the road on, a tile pipeline's rewrite is the plugin's own (nvmtl_tile_rewrite.h, the translator's byte
# for byte: tools/test_tile_rewrite.c) and its kernel is made as newFunctionWithName: makes one, its SPIR-V on demand
# through the same translation of the text as the SPIR-V road's
def tile_own(s):
    dv, an = strip_comments(s["plugin/NVMTLDevice.m"]), strip_comments(s["plugin/NVMTLAirNir.m"])
    f = body(dv, 'id nvmtl_tile_compute_pipeline(NVMTLRenderPipelineState *tp, uint32_t tw, uint32_t th, NSString **why) {')
    sp = body(an, 'NSData *nvmtl_function_spirv(NVMTLFunction *f, const char *why)')
    return ('road ? nvmtl_tile_rewrite_own(tp->_tileFn->_air, tw, th, samples, &w)' in f and
            ': nvmtl_tile_rewrite(tp->_tileFn->_air, tw, th, samples, &w)' in f and 'if (!nvmtl_air_nir_lazy(v)) v = nil;' in f and
            'spv = nvmtl_tile_kernel_spirv(f->_air, f->_fc, &e);' in sp and '#include "nvmtl_tile_rewrite.h"' in s["plugin/NVMTLDevice.m"])

# round 19 (NVK version 13): with fetch emulated by copies the road reads [[color(n)]] as nvmtl_fetch_copy.h rewrites the
# SPIR-V road's module (NVMTL_AIR_NIR_FETCH_COPY) and binds the copies' layout; programmable sample positions take it too
def fetch_copy_road(s):
    an, vk = strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["plugin/nvmtl_vk.c"])
    # plan-2: a direct read with fetch off makes the same module (the pass's own views at set 3)
    return ('return g_air_nir_v6 && (!nvmtl_vk_fetch_texture_active() || g_air_nir_v13);' in an and
            'nvmtl_air_nir_fetch_ok() && nvmtl_vk_fetch_texture_active() ? NVMTL_AIR_NIR_FETCH_COPY : 0' in an and
            'out->fetch_copy = nvmtl_fetch_copy_on() ? cin : 0;' in vk and 'out->fetch_direct = nvmtl_fetch_direct_on() ? cin : 0;' in vk and
            'int nvmtl_vk_fetch_texture_active(void) { return nvmtl_fetch_copy_on() || nvmtl_fetch_direct_on(); }' in vk and
            'sl2[3] = g_fcopyLayout; nsl = 4;' in vk)
# round 19 (version 13): an amplified pipeline takes the road first (NVMTL_AIR_NIR_AMPLIFIED, its view mask), the
# translator's variants only when it does not; amplification with tessellation stays refused as the SPIR-V road's
def amp_road(s):
    dv, an, vk = strip_comments(s["plugin/NVMTLDevice.m"]), strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["plugin/nvmtl_vk.c"])
    return ('if (nvmtl_air_nir_amp_ok() && vf->_air.length && (noFrag || ff->_air.length)) ampWant = want;' in dv and
            'if (ampWant) { NSString *aw = nvmtl_amp_spirv_variants(&vf, &ffx, ff, noFrag, a8mask, ampWant); if (aw) return nvmtl_fail(err, aw); }' in dv and
            'const BOOL onNir = !(ampWant && tess) &&' in dv and
            'if (amp > 1) { req.flags |= NVMTL_AIR_NIR_AMPLIFIED; req.amplification_count = amp; }' in an and
            vk.count('out->view_mask = g_mv_views ? rt->view_mask : 0u;') == 2)
def sample_positions_road(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    return 'if (samplePayload && samplePayload != [NSNull null] && !g_air_nir_v13)' in an

def tile_twins(s):
    ob = strip_comments(s["plugin/NVMTLObjects.m"])
    sv = body(ob, 'static void *nvmtl_storage_view_for(NVMTLCommandBuffer *cb, NVMTLTexture *t, BOOL writes) {')
    dt = body(ob, '- (void)dispatchThreadsPerTile:(MTLSize)threadsPerTile {')
    a, b, c = dt.find('_cb->_tileAttach = att;'), dt.find('[ce setTexture:_colTex[i] atIndex:NVMTL_TILE_TEXTURE_BASE + i]'), dt.find('_cb->_tileAttach = nil;')
    return ('[cb->_tileAttach containsObject:t]' in sv and '!(usage & MTLTextureUsageShaderWrite) && !tileAtt)' in sv and
            0 <= a < b < c and dt.find('[ce endEncoding];') < c)

def text_ir_setjmp(s):
    fe = strip_comments(s["nvk/air/air_to_nir.c"])
    f = body(fe, 'nvmtl_air_to_nir_v1(void *device, const struct nvmtl_air_nir_request *req, struct nvmtl_air_nir_result *res)\n{')
    a, b = f.find('if (setjmp(t->fail) == 0) {'), f.find('L.LLVMContextDispose(ctx);')
    region = f[a:b]
    return a >= 0 and b > a and not re.search(r'\bbuf\s*=[^=]', region) and 'if (buf && !text)' in region

def size_twin(s):
    ob = strip_comments(s["plugin/NVMTLObjects.m"])
    return ob.count('selected = nvmtl_air_nir_for_size(selected, l);') == 3

# --- render pipelines (round 4) ----------------------------------------------------------------------------------------
def render_fallback(s):
    dv = strip_comments(s["plugin/NVMTLDevice.m"])
    m = body(dv, '- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)err {')
    ask = m.find('nvmtl_air_nir_render_wanted(vf, ff, noFrag, a8mask, amplified, samplePayload, tess, &nirWhy) &&')
    make = m.find('!nvmtl_air_nir_render_pipeline(vf, ff, &rt, vin.nattr ? &vin : NULL, rsc, vdesc, tess ? &rtd : NULL, &ps->_p, &nirWhy)')
    note = m.find('nvmtl_air_nir_render_note(vf, noFrag ? nil : ff, onNir, onNir ? nil : nirWhy,')
    ret = m.find('return ps;', note)
    link, spv = m.find('NSData *flk = nvmtl_varying_link(vf, ffx);'), m.find('prc = nvmtl_vk_pipeline_create_rt(')
    # after the multiview variants (they set rt.view_mask) and before the SPIR-V road's link and pipeline
    mv = m.find('rt.view_mask = mask;')
    return 0 <= mv < ask < make < note < ret < link < spv and 'if (onNir) {' in m[note:ret]

# round 15: the no-fragment refusals as round 14 left them (a pipeline with no fragment function takes the road with the
# empty fragment; 51d59b0b changed the lines and this list was not)
RENDER_REFUSALS = ('if (!ff || (noFrag && ff != nvmtl_empty_fragment()))', 'if (vf->_spirvOnly || (!noFrag && ff->_spirvOnly))',
                   'if (getenv("NVMTL_BDA_PROBE_FILE"))',
                   'if (a8mask && !g_air_nir_v11)', 'if (amplified)', 'if (tess && !g_air_nir_v8)',
                   'if (!g_air_nir_v11 && (nvmtl_gl_uniform_index(vf) < 32 || (!noFrag && nvmtl_gl_uniform_index(ff) < 32)))',
                   'if (!ff->_spirvLazy && nvmtl_spirv_fetch_mask(ff->_spirv.bytes, ff->_spirv.length) && !nvmtl_air_nir_fetch_ok())',
                   'if (!g_air_nir_v11 && !ff->_spirvLazy && nvmtl_spirv_stencil_emu(ff->_spirv.bytes, ff->_spirv.length))',
                   'if (samplePayload && samplePayload != [NSNull null] && !g_air_nir_v13)', 'nvmtl_app_profile_edit_module(g_app_profile')
def render_rewrites(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    w = body(an, 'BOOL nvmtl_air_nir_render_wanted(')
    return all(r in w for r in RENDER_REFUSALS) and w.count('return NO;') >= len(RENDER_REFUSALS)

# --- round 10: post-tessellation vertex functions on the road ---------------------------------------------------------
def tess_road(s):
    an, vk, dv = strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["plugin/nvmtl_vk.c"]), strip_comments(s["plugin/NVMTLDevice.m"])
    fl = body(an, 'static uint32_t nvmtl_air_nir_flags(uint32_t extra, BOOL render)')
    rp = body(an, 'int nvmtl_air_nir_render_pipeline(')
    spv = body(vk, 'const void *vin_, uint32_t samples, const nvk_tess_desc *td, const nvk_rt *rt, void *out_, int uniform_layout)\n{')
    nirp = body(vk, 'static int nvmtl_vk_pipeline_create_nir_layout(void *vnir, const struct nvmtl_air_nir_result *vres, void *fnir,\n                                               const struct nvmtl_air_nir_result *fres, const nvk_rt *rt,\n                                               const nvk_vertex_input *vin, uint32_t samples, const nvk_tess_desc *td,\n                                               nvk_pipeline *out_, int uniform_layout)\n{')
    m = body(dv, '- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)err {')
    # the modes the SPIR-V road sets on its module, the same expressions in the road's request
    modes = ('td->partition == 2 ? 3' in spv and 'td->partition == 3 ? 2' in spv and '((td->winding == 0) != fl) ? 5 : 4' in spv
             and '@(td->partition == 2 ? 3u : td->partition == 3 ? 2u : 1u)' in rp and '@(((td->winding == 0) != fl) ? 5u : 4u)' in rp)
    return (modes and '(render && g_air_nir_v8 ? NVMTL_AIR_NIR_TESS : 0)' in fl
            and 'vres.tess_domain != td->patch_type || vres.tess_control_points != td->n' in rp
            and 'nvmtl_air_nir_tese(vres, &t0, &why)' in nirp
            and 'nvmtl_tess_make_tcs(&t0, td, vin, pidloc, out->tess_vb, &nvb, &tcn, why2, sizeof why2)' in nirp
            and 'if (!td && nvmtl_vertex_input_build(' in nirp
            and 'if (td) pc[npc++] = (VkPushConstantRange){ VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT, 0, NVMTL_TESS_PC_BYTES };' in nirp
            and 'td ? VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT : VK_SHADER_STAGE_VERTEX_BIT' in nirp
            and m.count('nvmtl_tess_desc_make(vf, d, ') == 2)

# --- round 8: framebuffer fetch and arrays of textures on the road ----------------------------------------------------
def fetch_road(s):
    an, vk = strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["plugin/nvmtl_vk.c"])
    fl = body(an, 'static uint32_t nvmtl_air_nir_flags(uint32_t extra, BOOL render)')
    nirp = body(vk, 'static int nvmtl_vk_pipeline_create_nir_layout(void *vnir, const struct nvmtl_air_nir_result *vres, void *fnir,\n                                               const struct nvmtl_air_nir_result *fres, const nvk_rt *rt,\n                                               const nvk_vertex_input *vin, uint32_t samples, const nvk_tess_desc *td,\n                                               nvk_pipeline *out_, int uniform_layout)\n{')
    return ('(render && nvmtl_air_nir_fetch_ok() ? NVMTL_AIR_NIR_COLOR_INPUTS : 0)' in fl
            and 'return g_air_nir_v6 && (!nvmtl_vk_fetch_texture_active() || g_air_nir_v13);' in an
            and 'out->fetch_mask = nvmtl_fbfetch_on() ? cin : 0;' in nirp and 'out->fetch_zero = nvmtl_fbfetch_on() ? 0 : cin;' in nirp
            and 'sl2[3] = g_fetchLayout; nsl = 4;' in nirp and 'if (cin && nvmtl_vk_fetch_texture_active() && nvmtl_vk_air_nir_version() < 13)' in nirp)

def heap_arrays(s):
    an, fe = strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["nvk/air/air_to_nir.c"])
    fl = body(an, 'static uint32_t nvmtl_air_nir_flags(uint32_t extra, BOOL render)')
    return ('(g_air_nir_v6 && nvmtl_vk_bindless_heap() ? NVMTL_AIR_NIR_HEAP : 0)' in fl
            and 'tex->texture_non_uniform = x->heap_slot != NULL;' in fe
            and 'if (!(t->req->flags & NVMTL_AIR_NIR_HEAP))' in fe
            and 'nir_umin(b, nir_u2u32(b, ptr->def), nir_imm_int(b, (int)x->count - 1))' in fe)

def render_requests(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    fl = body(an, 'static uint32_t nvmtl_air_nir_flags(uint32_t extra, BOOL render)')
    rp = body(an, 'int nvmtl_air_nir_render_pipeline(')
    sh = body(an, 'static int nvmtl_air_nir_shader(')
    ky = body(an, 'static void nvmtl_air_nir_key_t(')   # round 13: the key is made there
    return ('(g_compute_unchecked && !render ? NVMTL_AIR_NIR_UNCHECKED : 0)' in fl and '(render ? NVMTL_AIR_NIR_VARYINGS : 0)' in fl
            and rp.count('NVMTL_AIR_NIR_ALIGN4') == 2 and 'nvmtl_air_nir_flags(extra, varyings != nil)' in sh
            and 'k[@"varyings"] = varyings;' in ky and '@"vertex_descriptor": vdesc' in rp and '@{ @"stage": @"fragment" }' in rp)

def render_link(s):
    an, dv = strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["plugin/NVMTLDevice.m"])
    rp = body(an, 'int nvmtl_air_nir_render_pipeline(')
    lk = body(dv, 'static NSData *nvmtl_varying_link(NVMTLFunction *vf, NVMTLFunction *ff) {')
    return ('nvmtl_varying_remap(vf, ff, remap, have, NULL)' in rp and 'link > 0 ? remap : NULL' in rp
            and 'nvmtl_varying_remap(vf, ff, remap, have, &unmatched)' in lk)

def fragment_set(s):
    fe = strip_comments(s["nvk/air/air_to_nir.c"])
    return ('t->set = t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT ? NVMTL_AIR_NIR_FRAGMENT_SET : 0;' in fe and
            fe.count('.desc_set = t->set') == 3 and fe.count('descriptor_set = t->set') >= 2 and
            not re.search(r'desc(riptor)?_set = 0', fe))

# --- phase 4 (round 5): functions made without the translator --------------------------------------------------------
def lazy_first(s):
    ob = strip_comments(s["plugin/NVMTLObjects.m"])
    plain = body(ob, '- (id<MTLFunction>)newFunctionWithName:(NSString *)name {')
    fc = body(ob, '- (id<MTLFunction>)newFunctionWithName:(NSString *)name constantValues:(MTLFunctionConstantValues *)cv error:(NSError **)error {')
    a, b = plain.find('if (nvmtl_air_nir_lazy(lf)) return lf;'), plain.find('[self nvmtlEntrySpirv:name error:&te]')
    c, d = fc.find('if (nvmtl_air_nir_lazy(lf)) {'), fc.find('spv = [self nvmtlEntrySpirv:name error:error]')
    e, g = fc.find('if (nvmtl_air_nir_lazy(lf)) {', d), fc.find('spec = nvmtl_translate_with_fc_cached(')
    return 0 <= a < b and 0 <= c < d and d < e < g and fc.count('nvmtl_air_nir_lazy(lf)') == 2

def lazy_off(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    lz = body(an, 'BOOL nvmtl_air_nir_lazy(NVMTLFunction *f)')
    ck = body(an, 'static int nvmtl_air_nir_refl_check_on(void)')
    return (all(x in lz for x in ('nvmtl_air_nir_refl_check_on()', 'g_app_profile', 'getenv("NVMTL_BDA_PROBE_FILE")',
                                  'if (!nvmtl_air_nir_on() || !g_air_nir_v5) return nvmtl_air_nir_lazy_no(f, @"(the road is off)");',
                                  'f->_spirvLazy = YES;', '@"__entry_"'))
            and 'return NO;' in body(an, 'static BOOL nvmtl_air_nir_lazy_no(NVMTLFunction *f, NSString *why)')
            and re.search(r'#if NVMTL_RELEASE\s*return 0;', ck) is not None)

def lazy_same(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    sp = body(an, 'NSData *nvmtl_function_spirv(NVMTLFunction *f, const char *why)')
    return ('@synchronized (f)' in sp and 'spv = nvmtl_translate_with_fc_cached(f->_air, f->_stage, f->_fname, f->_fc, idx, sz, pay, n, &e);' in sp
            and 'spv = [(NVMTLLibrary *)f->_lib nvmtlEntrySpirv:f->_fname error:&err];' in sp and 'f->_spirvLazy = NO;' in sp)

def spirv_roads(s):
    dv = strip_comments(s["plugin/NVMTLDevice.m"])
    cm = body(dv, '- (id<MTLComputePipelineState>)newComputePipelineStateWithFunction:(id<MTLFunction>)fn error:(NSError **)err {')
    rm = body(dv, '- (id<MTLRenderPipelineState>)newRenderPipelineStateWithDescriptor:(MTLRenderPipelineDescriptor *)d error:(NSError **)err {')
    c1, c2 = cm.find('if (!nvmtl_function_spirv(f, nirWhy'), cm.find('nvmtl_vk_compute_pipeline_create(f->_spirv.bytes, f->_spirv.length, &ps->_p)')
    r1, r2 = rm.find('NSData *vsp = nvmtl_function_spirv(vf,'), rm.find('NSData *flk = nvmtl_varying_link(vf, ffx);')
    only = rm.find('if (vf->_roadOnly || ff->_roadOnly)')
    return 0 <= c1 < c2 and 0 <= only < r1 < r2 and 'nvmtl_function_has_spirv(f)' in cm

def refl_readers(s):
    an, em = strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["plugin/NVMTLEmbedded.m"])
    ll = strip_comments(s["plugin/NVMTLLibraryLoad.m"])
    direct = sum(len(re.findall(r'nvmtl_reflect_air_cached\(', t)) for k, t in s.items())
    return ('nvmtl_function_reflection(f);' in body(an, 'static int nvmtl_air_nir_reflected_statics_w(') and
            'nvmtl_function_reflection(fn)' in body(em, 'static NSArray<NSArray *> *nvmtl_static_samplers(NVMTLFunction *fn)') and
            'nvmtl_function_reflection(function);' in body(ll, 'NSArray<NSDictionary *> *nvmtl_embedded_bindings(NVMTLFunction *function)') and
            # its definition, nvmtl_function_reflection, the check run, and (round 24) nvmtl_translator_reflection, which
            # only the frontend's reflection reads, for a function whose result says a buffer's access is the
            # translator's (NVMTL_AIR_NIR_RES_REFLECT_ACCESS)
            direct == 4 and
            'return nvmtl_reflect_air_cached(f, f->_air, f->_stage, e, elen);' in body(ll, 'NSData *nvmtl_translator_reflection(') and
            sum(len(re.findall(r'nvmtl_translator_reflection\(f, ', t)) for k, t in s.items()) == 1 and
            'nvmtl_translator_reflection(f, te, sizeof te)' in body(an, 'static NSDictionary *nvmtl_air_nir_function_reflection('))

def version_guard(s):
    an, vk = strip_comments(s["plugin/NVMTLAirNir.m"]), strip_comments(s["plugin/nvmtl_vk.c"])
    lz = body(an, 'BOOL nvmtl_air_nir_lazy(NVMTLFunction *f)')
    vr = body(an, 'NVMTLComputePipelineState *nvmtl_air_nir_variant(')
    st = body(an, 'NSArray *nvmtl_air_nir_sampler_stages(')
    return ('!g_air_nir_v5' in lz and 'samplers.count && !g_air_nir_v5' in vr and '!g_air_nir_v5' in st and
            'g_air_nir_v5 = nvmtl_vk_air_nir_version() >= 5;' in an and
            'pnvk_air_nir_version ? pnvk_air_nir_version() : 4' in vk and 'dlsym(g_lib, "nvmtl_air_nir_version_v1")' in vk)

def sampler_states(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    vr = body(an, 'NVMTLComputePipelineState *nvmtl_air_nir_variant(')
    tr = body(an, 'static int nvmtl_air_nir_translate(')
    sb = body(an, 'int nvmtl_air_nir_safe_build(')
    return ('nvmtl_air_nir_sampler_words_all(samplers, why)' in vr and 'req.flags |= NVMTL_AIR_NIR_SAMPLER_STATES;' in tr and
            'o.count != 3' in sb and 'sw = [o[2] count] ? o[2] : nil' in sb)

def gpu_fault_hooks(s):
    vk = strip_comments(s["plugin/nvmtl_vk.c"])
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    ob = strip_comments(s["plugin/NVMTLObjects.m"])
    dr = body(vk, 'static void nvmtl_vk_note_dropped(')
    ls = body(vk, 'static void nvmtl_vk_note_loss(')
    on = body(an, 'static int nvmtl_air_nir_on(void)')
    fs = body(an, 'NVMTLComputePipelineState *nvmtl_air_nir_for_size(')
    return ('nvmtl_air_nir_gpu_fault(' in dr and 'nvmtl_air_nir_gpu_fault(' in ls and
            '!atomic_load_explicit(&g_air_nir_fallen' in on and 'fallen' in fs and
            'nvmtl_air_nir_render_bound(' in ob)

def nan_to_zero(s):
    nk = strip_comments(s["nvk/air/air_to_nir.c"])
    cv = body(nk, 'air_convert(struct air_tr *t,')
    f2 = body(nk, 'air_f2int(nir_builder *b,')
    return ('air_f2int(b, x, bits' in cv and 'case OP_FPTOSI: return air_f2int(' in nk and 'air_fisnan(b, x)' in f2 and
            'nir_f2iN(' not in cv)

def ws_marker(s):
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    mk = body(an, 'static NVMTLComputePipelineState *nvmtl_air_nir_make(')
    rp = body(an, 'int nvmtl_air_nir_render_pipeline(')
    on = body(an, 'static int nvmtl_air_nir_on(void)')
    return ('nvmtl_air_nir_ws_arm();' in mk and 'nvmtl_air_nir_ws_arm();' in rp and
            'access(g_air_nir_ws_marker, F_OK) == 0' in on)

# --- round 15: the translator's ignored globals, its static-initializer order, a handle stored into a local ----------
def ignored_globals(s):
    c = strip_comments(s["nvk/air/air_to_nir.c"])
    ig = body(c, 'static bool\nair_translator_ignored_global(const char *line, size_t len)\n{')
    dd = body(c, 'static int\nair_dedupe_globals(const char *text, size_t size, char **out, size_t *out_n, char *why, size_t why_n)\n{')
    sp = body(c, 'air_fc_specialize(struct air_tr *t, LLVMContextRef ctx)\n{')
    return (all(g in ig for g in ('"@llvm.global_ctors"', '"@llvm.global_dtors"', '"@llvm.used"', '"@llvm.compiler.used"'))
            and 'if (air_translator_ignored_global(line, len)) {' in dd and 'llvm.global_ctors' not in sp
            and 'strcmp(section, "air.static_init")' in sp)

# round 30: a process on the road needs no translator: its entries' tag, the library index's and the address table's form
# are the plugin's own, and the translator's library is opened only by what asks for it (nvmtl_xlate_ready, lazily)
def road_without_translator(s):
    ll = strip_comments(s["plugin/NVMTLLibraryLoad.m"])
    vk = strip_comments(s["plugin/nvmtl_vk.c"])
    an = strip_comments(s["plugin/NVMTLAirNir.m"])
    idx = body(ll, 'static NSString *nvmtl_idx_path(')
    unc = body(ll, 'NSDictionary<NSString *, NSData *> *nvmtl_index_metallib_uncached(')
    ubo = body(vk, 'static int nvmtl_table_ubo(')
    cbuf = body(vk, 'static int nvmtl_uniform_cbuf_on(')
    refl = body(an, 'static NSDictionary *nvmtl_air_nir_function_reflection(')
    return ('nvmtl_idx_tag()' in idx and 'nvmtl_xlate_ready' not in idx and 'gXlateTag' not in idx and
            'nvmtl_xlate_ready' not in unc and 'nvmtl_xlate_ready' not in ubo and 'xlate_' not in cbuf and
            'nvmtl_roadcache_path_air(ad, tail, @"nrf1")' in refl and
            'nvmtl_road_tag_set(g_air_nir_ids.UTF8String, nvmtl_vk_air_nir_version())' in an)

def local_handle_store(s):
    c = strip_comments(s["nvk/air/air_to_nir.c"])
    st = c[c.find('   case OP_STORE: {\n      struct air_val *p = air_get(t, L.LLVMGetOperand(inst, 1));'):]
    st = st[:st.find('   case OP_EXTRACTELEMENT:')]
    return ('p->kind == AIR_SCRATCH && air_local_field_static(L.LLVMGetOperand(inst, 1))' in st
            and '(v->kind == AIR_TEXTURE || v->kind == AIR_SAMPLER) && !v->def' in st
            and 'air_store_mem(t, p, nir_imm_int64(&t->b, 0)' in st)

CHECKS = [
    ("a GPU fault turns the road off in the process: the channel-rebuild and device-loss paths tell it, binds and dispatches switch to the SPIR-V twins", gpu_fault_hooks,
     ("plugin/nvmtl_vk.c", '    nvmtl_air_nir_gpu_fault("a channel rebuild dropped a command buffer");\n', '')),
    ("every float-to-integer conversion of the frontend turns a NaN into 0, as Metal and the translator do", nan_to_zero,
     ("nvk/air/air_to_nir.c", '      return air_f2int(b, x, bits, kto == \'s\');', "      return kto == 's' ? nir_f2iN(b, x, bits) : nir_f2uN(b, x, bits);")),
    ("WindowServer's crash marker is set before its first pipeline on the road and turns a later start off", ws_marker,
     ("plugin/NVMTLAirNir.m", '    nvmtl_air_nir_ws_arm();\n    NVMTLComputePipelineState *ps = [NVMTLComputePipelineState new];', '    NVMTLComputePipelineState *ps = [NVMTLComputePipelineState new];')),
    ("NVMTL_AIR_NIR is read once, in one place, through nvmtl_air_nir_switch", switch_once,
     ("plugin/NVMTLAirNir.m", 'BOOL nvmtl_air_nir_wanted(NVMTLFunction *f, BOOL replaced, NSString **why)\n{',
      'BOOL nvmtl_air_nir_wanted(NVMTLFunction *f, BOOL replaced, NSString **why)\n{\n    if (getenv("NVMTL_AIR_NIR")) return NO;')),
    ("NVK's five exports are looked up only when NVK was opened directly, on NVIDIA, all or none", exports_direct,
     ("plugin/nvmtl_vk.c", '                    pnvk_air_to_nir = NULL;   // all five or none', '                    ;')),
    ("newComputePipelineState asks the road first and makes the SPIR-V pipeline whenever it gave none, with the reason", fallback,
     ("plugin/NVMTLDevice.m", 'nvmtl_air_nir_note(f, 0, NO, nirWhy,', 'nvmtl_air_nir_note(f, 0, NO, nil,')),
    ("every way the road gives no pipeline says why", reasons,
     ("plugin/NVMTLAirNir.m", '            *why = @"its constexpr samplers would not sit at the slots the translator\'s reflection binds";\n', '')),
    ("the shader cache key carries AIR, entry, constants, size, lengths, flags and NVK's and LLVM's identity", cache_key,
     ("plugin/NVMTLAirNir.m", '@"threadgroup": tgLen ?: @{},', '')),
    ("a process on the road names its entries and its library index, and picks the table's form, without the translator", road_without_translator,
     ("plugin/nvmtl_vk.c", '        const char *e = getenv("NVMTL_TABLE_SSBO");\n        v = g_scalar_layout && !(e && e[0] == \'1\');',
      '        (void)nvmtl_xlate_ready();\n        const char *e = getenv("NVMTL_TABLE_SSBO");\n        v = g_scalar_layout && !(e && e[0] == \'1\');')),
    ("a threadgroup-size variant on the road is a copy of its NIR, and destroy frees the NIR", variants,
     ("plugin/nvmtl_vk.c", 'if (ni.nir) pnvk_air_nir_free(ni.nir);', '')),
    ("a stage-in kernel (its AIR the translator's rewrite) stays on SPIR-V", rewrites_stay,
     ("plugin/NVMTLLibraryLoad.m", '    sf->_spirvOnly = YES;', '')),
    ("a mesh pipeline's lowered stages may take the road", mesh_road,
     ("plugin/NVMTLDevice.m", 'f->_spirvOnly = NO; f->_meshText = YES;', 'f->_spirvOnly = YES; f->_meshText = YES;')),
    ("a tile function's rewrite (a compute kernel's AIR) may take the road", tile_road,
     ("plugin/NVMTLDevice.m", 'v->_stage = @"kernel"; v->_spirvOnly = NO;', 'v->_stage = @"kernel"; v->_spirvOnly = YES;')),
    ("a tile dispatch's colour attachments get storage twins whatever their usage", tile_twins,
     ("plugin/NVMTLObjects.m", '!(usage & MTLTextureUsageShaderWrite) && !tileAtt)', '!(usage & MTLTextureUsageShaderWrite))')),
    ("a dispatch of a size the road does not run takes the kernel's SPIR-V twin (three dispatch paths)", size_twin,
     ("plugin/NVMTLObjects.m", '    selected = nvmtl_air_nir_for_size(selected, l);\n    if (nvmtl_vk_tg_reject(l, NULL,', '    if (nvmtl_vk_tg_reject(l, NULL,')),
    ("the frontend's text-IR parse changes nothing between setjmp and longjmp", text_ir_setjmp,
     ("nvk/air/air_to_nir.c", '      if (buf && text) {', '      if (buf && text) {\n         buf = NULL;')),
    ("newRenderPipelineState asks the road first, after the multiview variants, and goes on to the SPIR-V road unchanged", render_fallback,
     ("plugin/NVMTLDevice.m", '          return ps;\n      }\n', '      }\n')),
    ("every pipeline whose stages the SPIR-V road rewrites stays on it (A8, multiview, tessellation, GL, fetch, stencil, ...)",
     render_rewrites, ("plugin/NVMTLAirNir.m", '    if (a8mask && !g_air_nir_v11) {', '    if (0) {')),
    ("a post-tessellation pipeline takes the road with a version-8 NVK: the SPIR-V road's modes, control and vertex stages "
     "from what the frontend's evaluation stage reads, its description made as the SPIR-V road's", tess_road,
     ("plugin/NVMTLAirNir.m", '@(td->partition == 2 ? 3u : td->partition == 3 ? 2u : 1u)', '@(td->partition == 2 ? 2u : td->partition == 3 ? 3u : 1u)')),
    ("a fragment's [[color(n)]] inputs take the road only with a version-6 NVK, by copies with a version-13 one, its pipeline "
     "with the SPIR-V road's set 3 and fetch masks", fetch_road,
     ("plugin/nvmtl_vk.c", 'out->fetch_mask = nvmtl_fbfetch_on() ? cin : 0;', 'out->fetch_mask = 0;')),
    ("an array element chosen at run time is read through the heap only when the plugin says it has one, non-uniform and "
     "clamped to the array", heap_arrays,
     ("nvk/air/air_to_nir.c", 'tex->texture_non_uniform = x->heap_slot != NULL;', '')),
    ("render stages are translated with the device's robustness, ALIGN4, their varyings, and keyed by them", render_requests,
     ("plugin/NVMTLAirNir.m", '(g_compute_unchecked && !render ? NVMTL_AIR_NIR_UNCHECKED : 0)', '(g_compute_unchecked ? NVMTL_AIR_NIR_UNCHECKED : 0)')),
    ("both roads link varyings by the one remap (nvmtl_varying_remap)", render_link,
     ("plugin/NVMTLAirNir.m", 'link > 0 ? remap : NULL', 'NULL')),
    ("with the road on, a tile pipeline's rewrite is the plugin's own and its kernel is made without the translator (round 19)",
     tile_own, ("plugin/NVMTLDevice.m", 'road ? nvmtl_tile_rewrite_own(tp->_tileFn->_air, tw, th, samples, &w)',
                'road ? nvmtl_tile_rewrite(tp->_tileFn->_air, tw, th, samples, &w)')),
    ("with fetch by copies or read directly (fetch off), a version-13 NVK reads [[color(n)]] as sampled images on the road "
     "(round 19, plan-2)", fetch_copy_road,
     ("plugin/NVMTLAirNir.m", 'return g_air_nir_v6 && (!nvmtl_vk_fetch_texture_active() || g_air_nir_v13);',
      'return g_air_nir_v6 && !nvmtl_vk_fetch_texture_active();')),
    ("an amplified pipeline takes the road first with a version-13 NVK, the translator's variants only after (round 19)", amp_road,
     ("plugin/NVMTLDevice.m", 'const BOOL onNir = !(ampWant && tess) &&', 'const BOOL onNir =')),
    ("programmable sample positions take the road with a version-13 NVK (round 19)", sample_positions_road,
     ("plugin/NVMTLAirNir.m", 'if (samplePayload && samplePayload != [NSNull null] && !g_air_nir_v13)',
      'if (samplePayload && samplePayload != [NSNull null])')),
    ("the frontend puts a fragment stage's resources in set 1, a vertex stage's and a kernel's in set 0", fragment_set,
     ("nvk/air/air_to_nir.c", '   x->var->data.descriptor_set = t->set;', '   x->var->data.descriptor_set = 0;')),
    ("newFunctionWithName: (and with constants) asks the frontend before the translator", lazy_first,
     ("plugin/NVMTLObjects.m", '        if (nvmtl_air_nir_lazy(lf)) return lf;\n', '')),
    ("the translator is left out only with the road on, no app profile, no check run (a development switch)", lazy_off,
     ("plugin/NVMTLAirNir.m", '    if (!nvmtl_air_nir_on() || !g_air_nir_v5) return nvmtl_air_nir_lazy_no(f, @"(the road is off)");\n    const uint64_t t0',
      '    const uint64_t t0')),
    ("a function's SPIR-V made on demand is what newFunctionWithName: made", lazy_same,
     ("plugin/NVMTLAirNir.m", '        f->_spirv = spv; f->_spirvLazy = NO;', '        f->_spirv = spv;')),
    ("every SPIR-V road reads the SPIR-V through nvmtl_function_spirv; a road-only variant never takes it", spirv_roads,
     ("plugin/NVMTLDevice.m", '    NSData *vsp = nvmtl_function_spirv(vf, "its render pipeline takes the SPIR-V road");', '    NSData *vsp = vf->_spirv;')),
    ("every reader of the reflection takes the function's own (the frontend's without the translator)", refl_readers,
     ("plugin/NVMTLEmbedded.m", '? nvmtl_function_reflection(fn) : nil;', '? nvmtl_reflect_air_cached(fn, fn->_air, fn->_stage, NULL, 0) : nil;')),
    ("an NVK older than version 5 gets no lazy function and no sampler state (it would ignore both)", version_guard,
     ("plugin/NVMTLAirNir.m", '    if (samplers.count && !g_air_nir_v5) {', '    if (0) {')),
    ("a pixel-coordinate sampler's variant on the road carries the state words, into the align guard's build too", sampler_states,
     ("plugin/NVMTLAirNir.m", '    if (at) req.flags |= NVMTL_AIR_NIR_SAMPLER_STATES;', '')),
    ("the frontend leaves out the four globals the translator never reads and runs the static initializers in define "
     "order, never by @llvm.global_ctors (round 15)", ignored_globals,
     ("nvk/air/air_to_nir.c", '      if (air_translator_ignored_global(line, len)) {', '      if (0) {')),
    ("a texture or sampler handle stored into a local object's field is the translator's 64-bit null (round 15)",
     local_handle_store, ("nvk/air/air_to_nir.c", 'air_store_mem(t, p, nir_imm_int64(&t->b, 0)', 'air_store(t, p, L.LLVMGetOperand(inst, 0)')),
]
for what, check, (path, old, new) in CHECKS:
    arm(what, check(src))
    mut = dict(src)
    if old not in mut[path]:
        arm(f"(negative control of '{what}': the text it removes is not in {path})", False); continue
    mut[path] = mut[path].replace(old, new, 1)
    arm(f"  ... and the check fails without it", not check(mut))

arm("plugin/nvmtl_air_nir_abi.h is nvk/air/nvmtl_air_nir_abi.h byte for byte",
    (root / "plugin/nvmtl_air_nir_abi.h").read_bytes() == (root / "nvk/air/nvmtl_air_nir_abi.h").read_bytes())
arm("NVMTLDevice.m imports NVMTLAirNir.m after nvmtl_vk.c and NVMTLLibraryLoad.m, whose statics it uses",
    0 <= src["plugin/NVMTLDevice.m"].find('#import "NVMTLLibraryLoad.m"') < src["plugin/NVMTLDevice.m"].find('#include "nvmtl_vk.c"')
    < src["plugin/NVMTLDevice.m"].find('#import "NVMTLAirNir.m"'))

with tempfile.TemporaryDirectory() as d:
    exe = pathlib.Path(d) / 't'
    b = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'plugin'),
                        str(root / 'tools/test_air_nir_plugin.c'), '-o', str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    arm('tools/test_air_nir_plugin.c builds without a warning', b.returncode == 0)
    if b.returncode: print(b.stdout[-1500:])
    else:
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        arm('tools/test_air_nir_plugin.c passes', r.returncode == 0)
        if r.returncode: print(r.stdout[-1500:])

# round 19: the plugin's tile rewrite against the translator's (tools/test_tile_rewrite.c), with NVMTL_TEST_TRANSLATOR
# (a libnvmtl_translate.dylib) and, if set, NVMTL_TEST_TILE_LIST (a list of tile functions' AIR text)
import os
with tempfile.TemporaryDirectory() as d:
    exe = pathlib.Path(d) / 'tr'
    b = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'plugin'),
                        str(root / 'tools/test_tile_rewrite.c'), '-o', str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    arm('tools/test_tile_rewrite.c builds without a warning', b.returncode == 0)
    if b.returncode: print(b.stdout[-1500:])
    elif os.environ.get('NVMTL_TEST_TRANSLATOR'):
        lst = os.environ.get('NVMTL_TEST_TILE_LIST')
        r = subprocess.run([str(exe), os.environ['NVMTL_TEST_TRANSLATOR']] + (['@' + lst] if lst else []),
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        arm('the plugin\'s tile rewrite is the translator\'s byte for byte: ' + (r.stdout.strip().splitlines() or ['?'])[-1], r.returncode == 0)
        if r.returncode: print(r.stdout[-1500:])

# round 20: the plugin's link of visible-function references against the translator's (tools/test_link_refs.c), with
# NVMTL_TEST_TRANSLATOR and NVMTL_TEST_LINK_ENTRIES ("path<TAB>stage" lines) and NVMTL_TEST_LINK_DEPS (module paths)
arm("nvmtl_link_stage links references with nvmtl_link_refs_text, the translator only where it declines or for a table",
    'nvmtl_link_refs_text(fn->_air.UTF8String' in src["plugin/NVMTLLibraryLoad.m"] and
    'if (orc == NVMTL_LINK_REFS_OK) rc = 0;' in src["plugin/NVMTLLibraryLoad.m"] and
    'nf->_linkTranslator = viaTranslator;' in src["plugin/NVMTLLibraryLoad.m"])
with tempfile.TemporaryDirectory() as d:
    exe = pathlib.Path(d) / 'lr'
    b = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'plugin'),
                        str(root / 'tools/test_link_refs.c'), '-o', str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    arm('tools/test_link_refs.c builds without a warning', b.returncode == 0)
    if b.returncode: print(b.stdout[-1500:])
    elif os.environ.get('NVMTL_TEST_TRANSLATOR') and os.environ.get('NVMTL_TEST_LINK_ENTRIES') and os.environ.get('NVMTL_TEST_LINK_DEPS'):
        r = subprocess.run([str(exe), os.environ['NVMTL_TEST_TRANSLATOR'], '@' + os.environ['NVMTL_TEST_LINK_ENTRIES'],
                            '@' + os.environ['NVMTL_TEST_LINK_DEPS']], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        arm('the plugin\'s link of visible-function references is the translator\'s byte for byte: ' +
            (r.stdout.strip().splitlines() or ['?'])[-1], r.returncode == 0)
        if r.returncode: print(r.stdout[-1500:])

# round 20: the plugin's link of a visible function table against the translator's (tools/test_link_tables.c), with
# NVMTL_TEST_TRANSLATOR and NVMTL_TEST_TABLE_ENTRIES ("path<TAB>stage<TAB>candidate-list" lines)
arm("nvmtl_link_stage links a table with nvmtl_link_tables_text, the translator only where it declines",
    'nvmtl_link_tables_text(fn->_air.UTF8String' in src["plugin/NVMTLLibraryLoad.m"] and
    'the C link declines this table; the translator links it' in src["plugin/NVMTLLibraryLoad.m"])
with tempfile.TemporaryDirectory() as d:
    exe = pathlib.Path(d) / 'lt'
    b = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'plugin'),
                        str(root / 'tools/test_link_tables.c'), '-o', str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    arm('tools/test_link_tables.c builds without a warning', b.returncode == 0)
    if b.returncode: print(b.stdout[-1500:])
    elif os.environ.get('NVMTL_TEST_TRANSLATOR') and os.environ.get('NVMTL_TEST_TABLE_ENTRIES'):
        r = subprocess.run([str(exe), os.environ['NVMTL_TEST_TRANSLATOR'], '@' + os.environ['NVMTL_TEST_TABLE_ENTRIES']],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        arm('the plugin\'s link of a visible function table is the translator\'s byte for byte: ' +
            (r.stdout.strip().splitlines() or ['?'])[-1], r.returncode == 0)
        if r.returncode: print(r.stdout[-1500:])

# round 20: the plugin's mesh lowering against the translator's (tools/test_mesh_lower.c), with NVMTL_TEST_TRANSLATOR and
# NVMTL_TEST_MESH_CASES ("mesh.ll<TAB>entry<TAB>mode<TAB>cap[<TAB>object.ll<TAB>object entry]" lines)
arm("nvmtlMeshVariant lowers with nvmtl_mesh_lower_text_fc (round 21: with the pipeline's constants) on the road, the "
    "translator where it declines, its stages made lazily",
    'nvmtl_mesh_lower_text_fc(of ? of->_air.UTF8String' in src["plugin/NVMTLDevice.m"] and
    'f->_meshText = YES;' in src["plugin/NVMTLDevice.m"] and
    'if (nvmtl_air_nir_on() && nvmtl_air_nir_lazy(f)) return f;' in src["plugin/NVMTLDevice.m"] and
    '} else if (f->_meshText) {' in src["plugin/NVMTLAirNir.m"])
with tempfile.TemporaryDirectory() as d:
    exe = pathlib.Path(d) / 'ml'
    b = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'plugin'),
                        str(root / 'tools/test_mesh_lower.c'), '-o', str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    arm('tools/test_mesh_lower.c builds without a warning', b.returncode == 0)
    if b.returncode: print(b.stdout[-1500:])
    elif os.environ.get('NVMTL_TEST_TRANSLATOR') and os.environ.get('NVMTL_TEST_MESH_CASES'):
        r = subprocess.run([str(exe), os.environ['NVMTL_TEST_TRANSLATOR'], '@' + os.environ['NVMTL_TEST_MESH_CASES']],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        arm('the plugin\'s mesh lowering is the translator\'s byte for byte: ' + (r.stdout.strip().splitlines() or ['?'])[-1],
            r.returncode == 0)
        if r.returncode: print(r.stdout[-1500:])

# round 31: no call into the translator's library without the library opened first (tools/check_xlate_guards.py: every
# call through one of its function pointers is an xl_* wrapper's, each opens the library and tests the pointer), and the
# linked text's optimization hints dropped before the frontend reads it (plugin/nvmtl_link_hints.h, tools/test_link_hints.c)
g = subprocess.run([sys.executable, str(root / 'tools/check_xlate_guards.py'), str(root / 'plugin')], stdout=subprocess.PIPE,
                   stderr=subprocess.STDOUT, text=True)
arm("every call into the translator's library opens it first and refuses plainly without it: " +
    (g.stdout.strip().splitlines() or ['?'])[0], g.returncode == 0)
if g.returncode: print(g.stdout[-1500:])
arm("nvmtl_link_stage drops the linked text's optimization hints (their metadata numbers are their modules')",
    'nvmtl_link_hints_dropped(lt, strlen(lt), &clean, &cn, &dropped)' in src["plugin/NVMTLLibraryLoad.m"])
with tempfile.TemporaryDirectory() as d:
    exe = pathlib.Path(d) / 'lh'
    b = subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'plugin'),
                        str(root / 'tools/test_link_hints.c'), '-o', str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    arm('tools/test_link_hints.c builds without a warning', b.returncode == 0)
    if b.returncode: print(b.stdout[-1500:])
    else:
        r = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        arm('a linked text\'s hints dropped: ' + (r.stdout.strip().splitlines() or ['?'])[-1], r.returncode == 0)
        if r.returncode: print(r.stdout[-1500:])

print('FAILED %d' % fails if fails else 'ok')
sys.exit(1 if fails else 0)
