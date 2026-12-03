/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * NVMTLAirNir.m - compute pipelines (docs/AIR-TO-NIR.md phase 2) and render pipelines (phase 3) through NVK's AIR-to-NIR
 * frontend (nvk/air). The render road is at the end of this file.
 *
 * newComputePipelineStateWithFunction: asks here first for every compute kernel. NVK reads the kernel's AIR (the text IR
 * the plugin keeps, with the function's function-constant values) and builds its NIR, and the pipeline is created from
 * that NIR with the layout every compute pipeline has. A kernel the frontend refuses, one whose function-constant set is
 * incomplete, one NVK will not make a pipeline of, or one whose constexpr samplers would not sit where the translator's
 * reflection binds them, takes the SPIR-V road exactly as before, and the reason is logged once per function. So do the
 * dispatches that bind a pixel-coordinate argument sampler (its state is known only then; the translator specializes for
 * it) and those of a threadgroup size the road does not run. NVMTL_AIR_NIR=0 sends every kernel to the SPIR-V road; the
 * road is off with an NVK that has no frontend (an older one, or the loader's). Since 3.0.24 WindowServer takes it too,
 * behind its crash marker (nvmtl_air_nir_ws_arm), and a GPU fault in any process turns it off there for the rest of the
 * process and for its next launches with the same driver build (nvmtl_air_nir_gpu_fault, the fallback list).
 *
 * The function still gets its SPIR-V when it is made (the fallback, the reflection and the hazard model read it), so in
 * this phase the road adds the frontend's work to the translator's rather than replacing it.
 *
 * Variants: a threadgroup-size variant is a copy of the kernel's NIR with the size changed (nvmtl_compute_variant); a
 * threadgroup-memory variant is translated again with the lengths (nvmtl_air_nir_variant); the align guard's build is
 * translated again with no buffer access promising more than 4 bytes (nvmtl_air_nir_safe_build).
 *
 * Cache: the frontend's result and the serialized NIR are kept in the plugin's shader cache (the spvcache folder, stage
 * "nir1", named and swept by the translator's build tag as every entry there is), keyed like the function-constant
 * SPIR-V entries (the AIR's digest, the entry, the constants) and by the threadgroup size, the threadgroup-memory lengths,
 * the request's flags and the identity of this NVK and of the LLVM library; a refusal is kept too. NVK's own pipeline
 * cache keeps the compiled binary, as it does the SPIR-V road's.
 *
 * Imported at the end of NVMTLDevice.m, after nvmtl_vk.c and NVMTLLibraryLoad.m, whose statics it uses.
 */
#include <mach-o/loader.h>

static _Thread_local int g_air_nir_force_spirv;   // set while the SPIR-V twin of a kernel on the road is made
static _Thread_local int g_air_nir_hit;           // the last shader nvmtl_air_nir_make took came from the shader cache
static char g_air_nir_llvm[PATH_MAX];              // air-runtime/libLLVM.dylib beside this plugin
static int g_air_nir_v5;                           // the NVK reads version 5: the reflection and the samplers' state
static int g_air_nir_v6;                           // the NVK reads version 6: [[color(n)]] inputs (framebuffer fetch)
static int g_air_nir_v7;                           // the NVK reads version 7: argument buffers, the heap's typed dummies
static int g_air_nir_v8;                           // the NVK reads version 8: post-tessellation vertex functions
static int g_air_nir_v9;                           // the NVK reads version 9: null textures
static int g_air_nir_v10;                          // the NVK reads version 10: kept buffers it is sure of, decided itself
static int g_air_nir_v11;                          // the NVK reads version 11: stencil export emulated as the SPIR-V road's
static int g_air_nir_v12;                          // the NVK reads version 12: a sampled cube read by texel through the read sampler
static int g_air_nir_v13;                          // the NVK reads version 13: [[color(n)]] read through copies (NVMTL_AIR_NIR_FETCH_COPY)
static int g_air_nir_v15;                          // the NVK reads version 15: the experimental mode (NVMTL_AIR_NIR_NO_ORACLE, round 26)
static int g_air_nir_v16;                          // version 16: the frontend decides what the descriptor retry asked (round 30)
static int nvmtl_air_nir_stage_in_ok(void) { return nvmtl_air_nir_on() && g_air_nir_v11; }
static NSString *g_air_nir_ids;                    // this NVK's and this LLVM's identity, in every cache key

// The log of this road: the plugin's log file, never the system log (a refusal message names what the frontend does not
// translate, and a release plugin sends every line with such words to the system log of every process).
static void nvmtl_air_nir_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void nvmtl_air_nir_line(const char *fmt, ...)
{
    char t[640]; va_list a; va_start(a, fmt); vsnprintf(t, sizeof t, fmt, a); va_end(a);
#if NVMTL_RELEASE
    if (!nvmtl_process_env_on()) return;
#else
    syslog(LOG_NOTICE, "NVMTL: %s", t);
#endif
    FILE *f = fopen(nvmtl_log_path(), "a"); if (f) { fprintf(f, "pid %d NVMTL: %s\n", getpid(), t); fclose(f); }
}

// The UUID of the Mach-O image that holds addr, as hex (an NVK build is told from another by it)
static int nvmtl_air_nir_image_uuid(const void *addr, char out[33])
{
    Dl_info i;
    if (!addr || !dladdr(addr, &i) || !i.dli_fbase) return -1;
    const struct mach_header_64 *h = (const struct mach_header_64 *)i.dli_fbase;
    if (h->magic != MH_MAGIC_64) return -1;
    const uint8_t *p = (const uint8_t *)(h + 1);
    for (uint32_t k = 0; k < h->ncmds; k++) {
        const struct load_command *lc = (const struct load_command *)p;
        if (lc->cmd == LC_UUID) {
            const struct uuid_command *u = (const struct uuid_command *)p;
            for (int b = 0; b < 16; b++) snprintf(out + 2 * b, 3, "%02x", u->uuid[b]);
            return 0;
        }
        p += lc->cmdsize;
    }
    return -1;
}

// The per-process fallback (nvmtl_air_nir_gpu_fault): set when a GPU fault in this process turned the road off
static _Atomic int g_air_nir_fallen;
static int g_air_nir_started;                      // the road was on when the process decided it
static char g_air_nir_off_path[PATH_MAX];           // this build's fallback list (nvmtl_air_nir.h), "" for none
static char g_air_nir_build[17];                    // this build's identity, hex (the list's and the marker's names)
static int g_air_nir_ws;                            // WindowServer (or the process a development plugin is told to treat so)
static char g_air_nir_ws_marker[PATH_MAX];          // WindowServer's crash marker (nvmtl_air_nir_ws_arm)

// The test hook (development plugins only): NVK_FAULT_INJECT=ws:<seconds>:<process> runs WindowServer's crash-marker
// logic in the process named, its clean minute the seconds given, so a test exercises it in a normal process. NVK
// takes no mode "ws" and ignores it.
static const char *nvmtl_air_nir_ws_hook(double *secs)
{
#if !NVMTL_RELEASE
    static char who[64]; static double s; static dispatch_once_t once;
    dispatch_once(&once, ^{
        const char *e = getenv("NVK_FAULT_INJECT");
        if (!e || strncmp(e, "ws:", 3)) return;
        char *end = NULL; const double v = strtod(e + 3, &end);
        if (!end || *end != ':' || !(v > 0) || !end[1] || strlen(end + 1) >= sizeof who) return;
        s = v; snprintf(who, sizeof who, "%s", end + 1);
    });
    if (secs) *secs = s;
    return who[0] ? who : NULL;
#else
    (void)secs; return NULL;
#endif
}

// The process the crash marker guards: WindowServer, or the one the test hook names
static int nvmtl_air_nir_is_ws(const char *me)
{
    if (me && !strcmp(me, "WindowServer")) return 1;
    const char *who = nvmtl_air_nir_ws_hook(NULL);
    return who && me && !strcmp(who, me);
}

// The seconds on the road after which WindowServer's start counts as clean: 60, or the test hook's
static double nvmtl_air_nir_ws_clean_s(void)
{
    double s = 0;
    return nvmtl_air_nir_ws_hook(&s) && s > 0 ? s : 60;
}

// Before WindowServer's first pipeline on the road: the crash marker, and a minute later, when no GPU fault turned
// the road off in between, its removal. A start that dies in that minute leaves it for the next one (nvmtl_air_nir_on).
static void nvmtl_air_nir_ws_arm(void)
{
    if (!g_air_nir_ws || !g_air_nir_ws_marker[0]) return;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        const int fd = open(g_air_nir_ws_marker, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0) { nvlog("air-nir: WindowServer's crash marker %s was not written (%s)", g_air_nir_ws_marker, strerror(errno)); return; }
        char line[64]; const int n = snprintf(line, sizeof line, "pid %d\n", getpid());
        (void)!write(fd, line, (size_t)n); close(fd);
        const double clean = nvmtl_air_nir_ws_clean_s();
        nvlog_notice("AIR to NIR in %s: the crash marker is set until %.0f s on the road pass cleanly (%s)", getprogname() ?: "?", clean, g_air_nir_ws_marker);
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(clean * NSEC_PER_SEC)), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
            if (atomic_load(&g_air_nir_fallen)) return;   // the fallback list keeps the road off now
            if (unlink(g_air_nir_ws_marker) == 0)
                nvlog_notice("AIR to NIR in %s: %.0f s on the road passed cleanly; the crash marker is cleared", getprogname() ?: "?", clean);
        });
    });
}

// This build's fallback list: in the plugin's shader-cache folder, named by a digest of this plugin's and this NVK's
// identity; the lists of other builds there are removed. 1 when this process's name is on it.
static int nvmtl_air_nir_off_listed_here(const char *ids)
{
    NSString *dir = nvmtl_spvcache_dir();
    char plug[33] = "unknown";
    nvmtl_air_nir_image_uuid((const void *)&nvmtl_air_nir_off_listed_here, plug);
    NSString *who = [NSString stringWithFormat:@"plugin %s %s", plug, ids ?: ""];
    const char *w = who.UTF8String ?: "";
    unsigned char h[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(w, (CC_LONG)strlen(w), h);
    char build[17], name[96];
    for (int i = 0; i < 8; i++) snprintf(build + 2 * i, 3, "%02x", h[i]);
    memcpy(g_air_nir_build, build, sizeof build);
    if (!dir || nvmtl_air_nir_off_name(name, sizeof name, build) ||
        snprintf(g_air_nir_off_path, sizeof g_air_nir_off_path, "%s/%s", dir.fileSystemRepresentation, name) >= (int)sizeof g_air_nir_off_path) {
        g_air_nir_off_path[0] = 0; return 0; }
    char mk[96];
    if (g_air_nir_ws && (nvmtl_air_nir_ws_marker_name(mk, sizeof mk, build) ||
        snprintf(g_air_nir_ws_marker, sizeof g_air_nir_ws_marker, "%s/%s", dir.fileSystemRepresentation, mk) >= (int)sizeof g_air_nir_ws_marker))
        g_air_nir_ws_marker[0] = 0;
    NSString *d = [dir copy]; NSString *keep = @(build);
    nvmtl_cache_io(^{
        DIR *dh = opendir(d.fileSystemRepresentation); if (!dh) return;
        struct dirent *de;
        while ((de = readdir(dh)))
            if (nvmtl_air_nir_off_stale(de->d_name, keep.UTF8String) ||
                (!strncmp(de->d_name, "airnir-ws-", 10) && strncmp(de->d_name + 10, keep.UTF8String, keep.length)))
                (void)unlink([d stringByAppendingPathComponent:@(de->d_name)].fileSystemRepresentation);
        closedir(dh);
    });
    int fd = open(g_air_nir_off_path, O_RDONLY | O_CLOEXEC); if (fd < 0) return 0;
    char text[16384]; const ssize_t n = read(fd, text, sizeof text); close(fd);
    return n > 0 && nvmtl_air_nir_off_listed(text, (size_t)n, getprogname());
}

// 1 when this process takes the road: NVMTL_AIR_NIR is not 0, NVK exports the frontend (opened directly), the plugin's
// air-runtime is beside it, the process is not on this build's fallback list, and for WindowServer, no start before
// this one left its crash marker. Decided once, and said once; a GPU fault later in the process turns it off for good
// (nvmtl_air_nir_gpu_fault).
static int nvmtl_air_nir_on(void)
{
    static dispatch_once_t once; static int on;
    dispatch_once(&once, ^{
        const char *e = getenv("NVMTL_AIR_NIR"), *me = getprogname();
        const char *off = NULL;
        Dl_info info; struct stat st;
        g_air_nir_ws = nvmtl_air_nir_is_ws(me);
        if (nvmtl_backend_proprietary()) off = "backend nvidia-proprietary: never taken, NVK and NAK are not in this process";
        else if (nvmtl_air_nir_boot_off) off = "boot argument nvairnir=0, the safe start: every pipeline is made from SPIR-V in every process";
        else if (!nvmtl_air_nir_switch(e, me)) off = "NVMTL_AIR_NIR=0";
        else if (nvmtl_vk_init() || !nvmtl_vk_air_nir_exports()) off = "this NVK has no AIR-to-NIR frontend, or was not opened directly";
        else if (!dladdr((const void *)&nvmtl_air_nir_on, &info) || !info.dli_fname ||
                 snprintf(g_air_nir_llvm, sizeof g_air_nir_llvm, "%s/air-runtime/libLLVM.dylib",
                          [@(info.dli_fname) stringByDeletingLastPathComponent].fileSystemRepresentation) >= (int)sizeof g_air_nir_llvm ||
                 stat(g_air_nir_llvm, &st) != 0)
            off = "the plugin's air-runtime is not beside it";
        else {
            char uuid[33] = "unknown";
            nvmtl_air_nir_image_uuid((const void *)pnvk_air_to_nir, uuid);
            g_air_nir_v5 = nvmtl_vk_air_nir_version() >= 5;
            g_air_nir_v6 = nvmtl_vk_air_nir_version() >= 6;
            g_air_nir_v7 = nvmtl_vk_air_nir_version() >= 7;
            g_air_nir_v8 = nvmtl_vk_air_nir_version() >= 8;
            g_air_nir_v9 = nvmtl_vk_air_nir_version() >= 9;
            g_air_nir_v10 = nvmtl_vk_air_nir_version() >= 10;
            g_air_nir_v11 = nvmtl_vk_air_nir_version() >= 11;
            g_air_nir_v12 = nvmtl_vk_air_nir_version() >= 12;
            g_air_nir_v13 = nvmtl_vk_air_nir_version() >= 13;
            g_air_nir_v15 = nvmtl_vk_air_nir_version() >= 15;
            g_air_nir_v16 = nvmtl_vk_air_nir_version() >= 16;
            g_air_nir_ids = [NSString stringWithFormat:@"nvk %s llvm %llu.%ld.%llu", uuid, (unsigned long long)st.st_size,
                             (long)st.st_mtimespec.tv_sec, (unsigned long long)st.st_ino];
            nvmtl_road_tag_set(g_air_nir_ids.UTF8String, nvmtl_vk_air_nir_version());   // round 30: the road's cache tag
            if (nvmtl_air_nir_off_listed_here(g_air_nir_ids.UTF8String))
                off = "the process faulted the GPU on the road before, with this driver build: it is on the fallback list";
            else if (g_air_nir_ws && g_air_nir_ws_marker[0] && access(g_air_nir_ws_marker, F_OK) == 0) {
                // the start before this one did not pass a clean minute on the road: on the list for the rest of the build
                char line[256];
                const int fd = open(g_air_nir_off_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
                if (fd >= 0 && nvmtl_air_nir_off_line(line, sizeof line, me)) (void)!write(fd, line, strlen(line));
                if (fd >= 0) close(fd);
                (void)unlink(g_air_nir_ws_marker);
                off = "its crash marker was left by a start that did not pass a clean minute on the road: on the fallback list for this driver build";
            } else on = 1;
        }
        g_air_nir_started = on;
        nvlog_notice("compute and render pipelines: AIR to NIR %s in %s (%s%s%s%s)", on ? "ON - a kernel or pipeline it does not take stays on the SPIR-V road" : "off",
                     me ? me : "?", off ? off : (e ? "NVMTL_AIR_NIR set, not 0" : "NVMTL_AIR_NIR unset"),
                     on && !g_air_nir_v5 ? "; this NVK's frontend is older than version 5: every function is made with the translator, and a "
                                           "pixel-coordinate sampler's variant stays on the SPIR-V road" : "",
                     !on && g_air_nir_off_path[0] ? ", " : "", !on && g_air_nir_off_path[0] ? g_air_nir_off_path : "");
    });
    return on && !atomic_load_explicit(&g_air_nir_fallen, memory_order_acquire);
}

// ---- the road's counts and its reasons --------------------------------------------------------------------------

// Round 14: every pipeline or function that goes to the SPIR-V road while the road is on, with why, once per function per
// process (up to 4096 functions): at the system log's default level in every build, release builds included, in the
// style of the "AIR to NIR ON" line, so a process whose caches cannot be read (SecurityAgent's are _securityagent's)
// says at its next start which of its functions took that road and why. what is the stage or "pipeline", name the
// function's (or a pipeline's two), why the frontend's refusal or the plugin's reason; never shader data.
static void nvmtl_air_nir_spirv_notice(const char *what, NSString *name, NSString *why)
{
    if (!g_air_nir_started || !name.length) return;
    static NSMutableSet *said; static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
    os_unfair_lock_lock(&lock);
    if (!said) said = [NSMutableSet new];
    const BOOL first = said.count < 4096 && ![said containsObject:name];
    if (first) [said addObject:name];
    os_unfair_lock_unlock(&lock);
    if (!first) return;
    char t[640];
    snprintf(t, sizeof t, "SPIR-V road in %s: %s %s: %s", getprogname() ?: "?", what ?: "function", name.UTF8String ?: "?",
             why.length ? why.UTF8String : "no reason given");
#if NVMTL_RELEASE
    syslog(LOG_NOTICE, "NullMoth: %s", t);   /* the default level, whatever words the reason holds */
    if (!nvmtl_process_env_on()) return;
    FILE *f = fopen(nvmtl_log_path(), "a"); if (f) { fprintf(f, "pid %d NVMTL: %s\n", getpid(), t); fclose(f); }
#else
    nvlog_line(t);
#endif
}

static _Atomic unsigned long long g_air_nir_roads[2], g_air_nir_variants[2], g_air_nir_fallbacks;
// Each compute pipeline counts on its road; the first time a function takes the road, or falls back with a reason, a
// line says so (up to 1024 functions), and the counts are logged at every power of two of their sum.
void nvmtl_air_nir_note(NVMTLFunction *f, int road, BOOL variant, NSString *why, uint64_t ns)
{
    road = road ? 1 : 0;
    atomic_fetch_add(variant ? &g_air_nir_variants[road] : &g_air_nir_roads[road], 1);
    if (why) atomic_fetch_add(&g_air_nir_fallbacks, 1);
    if (f && (road || why)) {
        static NSMutableSet *said; static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
        NSString *key = [NSString stringWithFormat:@"%@%s%d", f->_fname ?: @"?", variant ? "/v" : "", road];
        os_unfair_lock_lock(&lock);
        if (!said) said = [NSMutableSet new];
        const BOOL first = said.count < 1024 && ![said containsObject:key];
        if (first) [said addObject:key];
        os_unfair_lock_unlock(&lock);
        if (first && road)
            nvmtl_air_nir_line("air-nir: kernel %s%s: AIR to NIR (%.2f ms, %s)", f->_fname.UTF8String ?: "?",
                               variant ? " (threadgroup-memory variant)" : "", (double)ns / 1e6,
                               g_air_nir_hit ? "its NIR from the shader cache" : "translated");
        else if (first)
            nvmtl_air_nir_line("air-nir: kernel %s%s stays on the SPIR-V road: %s", f->_fname.UTF8String ?: "?",
                               variant ? " (variant)" : "", why.UTF8String ?: "?");
    }
    if (f && !road && why) nvmtl_air_nir_spirv_notice(variant ? "kernel variant" : "kernel", f->_fname, why);   // round 14
    const unsigned long long n = atomic_load(&g_air_nir_roads[0]) + atomic_load(&g_air_nir_roads[1]) +
                                 atomic_load(&g_air_nir_variants[0]) + atomic_load(&g_air_nir_variants[1]);
    if (n && !(n & (n - 1)))
        nvlog_notice("compute roads in %s: AIR to NIR %llu pipeline(s) and %llu variant(s), SPIR-V %llu pipeline(s) and %llu "
                     "variant(s); %llu took the SPIR-V road after AIR to NIR said no", getprogname() ?: "?",
                     atomic_load(&g_air_nir_roads[1]), atomic_load(&g_air_nir_variants[1]), atomic_load(&g_air_nir_roads[0]),
                     atomic_load(&g_air_nir_variants[0]), atomic_load(&g_air_nir_fallbacks));
}

// ---- the frontend, through the shader cache ----------------------------------------------------------------------

// Whether a fragment stage's [[color(n)]] inputs (framebuffer fetch) are the road's: with an NVK of version 6. The road's
// pipeline then binds the pass's colour views (or the dummy image with fetch off) at set 3 exactly as the SPIR-V road's
// does (nvmtl_vk_pipeline_create_nir). Where the process emulates fetch by copies (NVMTL_FETCH_COPY, WindowServer's
// nvfetchcopy=1), which rewrites the SPIR-V road's module (nvmtl_fetch_copy.h), an NVK of version 13 reads them as that
// rewrite does (NVMTL_AIR_NIR_FETCH_COPY: texel fetches of the copies, round 19); an older one leaves such a pipeline to
// the SPIR-V road.
// Plan-2: with fetch off the reads are also sampled images when read directly (nvmtl_vk.c, nvmtl_fetch_direct_on), the same
// module with the pass's own views at set 3.
static int nvmtl_air_nir_fetch_ok(void) { return g_air_nir_v6 && (!nvmtl_vk_fetch_texture_active() || g_air_nir_v13); }
// Round 19: whether an amplified pipeline (multiview) may take the road: an NVK of version 13 (NVMTL_AIR_NIR_AMPLIFIED)
int nvmtl_air_nir_amp_ok(void) { return nvmtl_air_nir_on() && g_air_nir_v13; }

// A render stage (varyings given) is made with the device's robustness, as every render pipeline is; a kernel without
// buffer robustness when compute pipelines are made so
static uint32_t nvmtl_air_nir_flags(uint32_t extra, BOOL render)
{
    // version 6: arrays of textures (an element chosen at run time through the bindless heap, as the translator reads it);
    // version 7: argument buffers, with the heap's five bindings (sampled and storage images, samplers, texel buffers),
    // and the typed dummies the translator is told of (nvmtl_translate_set_caps bit 3, NVMTLLibraryLoad.m)
    extern int nvmtl_typed_dummies_wanted(void);
    extern int nvmtl_vk_bindless_heap_bindings(void);
    extern int nvmtl_vk_min_lod(void);
    extern int nvmtl_vk_read_sampler_wanted(void);
    extern int nvmtl_level_views_on(void);
    return NVMTL_AIR_NIR_TEXT_IR | NVMTL_AIR_NIR_FC_VALUES | NVMTL_AIR_NIR_TG_DEFAULT
         | (nvmtl_table_ubo() ? 0 : NVMTL_AIR_NIR_TABLE_SSBO) | (g_compute_unchecked && !render ? NVMTL_AIR_NIR_UNCHECKED : 0)
         | (render ? NVMTL_AIR_NIR_VARYINGS : 0) | (render && nvmtl_air_nir_fetch_ok() ? NVMTL_AIR_NIR_COLOR_INPUTS : 0)
         | (render && nvmtl_air_nir_fetch_ok() && nvmtl_vk_fetch_texture_active() ? NVMTL_AIR_NIR_FETCH_COPY : 0)
         | (g_air_nir_v6 ? NVMTL_AIR_NIR_TEXTURE_ARRAYS : 0) | (g_air_nir_v6 && nvmtl_vk_bindless_heap() ? NVMTL_AIR_NIR_HEAP : 0)
         | (g_air_nir_v7 && nvmtl_vk_bindless_heap_bindings() == 5 ? NVMTL_AIR_NIR_ARGBUF : 0)
         | (g_air_nir_v7 && nvmtl_typed_dummies_wanted() ? NVMTL_AIR_NIR_TYPED_DUMMIES : 0)
         | (getenv("NVMTL_NO_PIXEL_HW_FILTER") ? NVMTL_AIR_NIR_NO_PIXEL_HW : 0)   // as the translator reads it
         | (render && g_air_nir_v8 ? NVMTL_AIR_NIR_TESS : 0)   // version 8: a post-tessellation vertex function
         | (g_air_nir_v8 && nvmtl_vk_min_lod() ? NVMTL_AIR_NIR_MIN_LOD : 0)   // and the translator's bit 4
         // version 9: null textures where the translator's bindless-all mode puts its placeholder (its development switch
         // NVMTL_NO_BINDLESS_ALL, which declares every texture argument a binding, would put it elsewhere)
         | (g_air_nir_v9 && nvmtl_vk_bindless_heap() ? NVMTL_AIR_NIR_NULL_TEXTURES : 0)
         // version 10: the buffers the translator keeps as descriptors, decided by the frontend when it is sure of the
         // translator's answer (the translator's module is then not made for it: nvmtl_air_nir_shader)
         | (g_air_nir_v10 ? NVMTL_AIR_NIR_KEPT_SELF : 0)
         // version 12 (round 14): a sampled cube read by texel through the heap's read sampler, as the translator reads it
         // with its capability bit 5 (nvmtl_vk_read_sampler_wanted)
         | (g_air_nir_v12 && nvmtl_vk_read_sampler_wanted() && nvmtl_vk_bindless_heap_bindings() >= 2 ? NVMTL_AIR_NIR_CUBE_READ : 0)
         // round 20: a write at a level other than 0 through the level views the table carries, as the translator writes
         // it with its capability bit 6 (an NVK of version 13 that knows the flag; an older one refuses such a write)
         | (g_air_nir_v13 && nvmtl_level_views_on() ? NVMTL_AIR_NIR_LEVEL_VIEWS : 0)
         // version 11 (round 13): a fragment's [[stencil]] export emulated as the SPIR-V road does (nvmtl_vk.c NVMTL_SEMU_DRAW)
         | (render && g_air_nir_v11 ? NVMTL_AIR_NIR_STENCIL_EMU : 0) | extra;
}

// The size the kernel is translated for: the translator's default (the module's SpecId defaults, as the SPIR-V road's
// creation-time pipeline is compiled for, nvmtl_cvar_seed.h), or 1x1x1. Every other size is a copy (nvmtl_compute_variant).
// A function newFunctionWithName: made without the translator (phase 4) has no SPIR-V yet: its size is its reflection's
// (the frontend's, the translator's TransformOptions default, which its SpecIds default to).
static void nvmtl_air_nir_local(NVMTLFunction *f, uint32_t local[3])
{
    uint32_t d[3];
    NSArray *ls = f->_spirvLazy && [f->_nrefl[@"local_size"] isKindOfClass:[NSArray class]] ? f->_nrefl[@"local_size"] : nil;
    if (f->_spirv.length >= 20 && nvmtl_cvar_seed_size((const uint32_t *)f->_spirv.bytes, f->_spirv.length / 4, d) &&
        nvmtl_air_nir_size_ok(d, g_lim.maxComputeWorkGroupSize, g_lim.maxComputeWorkGroupInvocations))
        memcpy(local, d, sizeof d);
    else if (ls.count == 3 && (d[0] = [ls[0] unsignedIntValue], d[1] = [ls[1] unsignedIntValue], d[2] = [ls[2] unsignedIntValue], 1) &&
             nvmtl_air_nir_size_ok(d, g_lim.maxComputeWorkGroupSize, g_lim.maxComputeWorkGroupInvocations))
        memcpy(local, d, sizeof d);
    else local[0] = local[1] = local[2] = 1;
}

// The frontend itself: the function's AIR text, its constants, the lengths, a render stage's varyings (user semantic to
// Location), the pixel-coordinate argument samplers' state words (slot to [word0, word1]); the status, and the result in
// *res (with NVMTL_AIR_NIR_REFLECT, res->reflection is the caller's to free())
// The buffers the translator's module keeps as storage-buffer descriptors, and how it reads and writes them (round 10)
struct nvmtl_air_nir_kept { uint32_t mask, guarded; uint8_t bits[32]; };

// a8: the A8Unorm colour attachments of the pipeline (round 13, version 11: NVMTL_AIR_NIR_A8_TARGETS)
// amp: the pipeline's vertex amplification count (round 19, version 13: NVMTL_AIR_NIR_AMPLIFIED), 0 for none
static int nvmtl_air_nir_translate(NVMTLFunction *f, NSDictionary *tgLen, uint32_t flags, const uint32_t local[3],
                                   NSDictionary<NSString *, NSNumber *> *varyings, NSDictionary *samplers,
                                   const struct nvmtl_air_nir_kept *descriptors, const uint32_t *tess, uint32_t a8,
                                   uint32_t amp, struct nvmtl_air_nir_result *res)
{
    memset(res, 0, sizeof *res); res->size = sizeof *res;
    const char *text = f->_air.UTF8String;
    if (!text) { snprintf(res->message, sizeof res->message, "the AIR is not UTF-8"); return NVMTL_AIR_NIR_BAD_AIR; }
    struct nvmtl_air_nir_request req = { sizeof req, flags, g_air_nir_llvm, text, strlen(text), f->_fname.UTF8String,
                                         { local[0], local[1], local[2] } };
    for (NSString *k in tgLen) {
        const NSInteger i = k.integerValue; const NSUInteger len = [tgLen[k] unsignedIntegerValue];
        if (i >= 0 && i < (NSInteger)NVMTL_AIR_NIR_MAX_BUFFERS && len <= UINT32_MAX) req.threadgroup_lengths[i] = (uint32_t)len;
    }
    const NSUInteger nfc = f->_fc.count;
    NSMutableData *packed = [NSMutableData dataWithLength:(nfc ? nfc : 1) * (2 * sizeof(uint32_t) + sizeof(uint8_t *))];
    NSMutableData *bytes = [NSMutableData data];
    uint32_t *idx = packed.mutableBytes, *sz = idx + (nfc ? nfc : 1);
    const uint8_t **pay = (const uint8_t **)(sz + (nfc ? nfc : 1));
    NSMutableArray *offsets = [NSMutableArray array];
    uint32_t n = 0;
    for (NSString *k in f->_fc) {
        NSArray *a = f->_fc[k];
        if (![a isKindOfClass:[NSArray class]] || !a.count || a.count > 256) {
            snprintf(res->message, sizeof res->message, "function constant %s cannot be handed over", k.UTF8String ?: "?");
            return NVMTL_AIR_NIR_BAD_REQUEST;
        }
        idx[n] = (uint32_t)k.integerValue; sz[n] = (uint32_t)a.count; [offsets addObject:@(bytes.length)];
        for (NSNumber *b in a) { const uint8_t v = (uint8_t)b.unsignedCharValue; [bytes appendBytes:&v length:1]; }
        n++;
    }
    for (uint32_t k = 0; k < n; k++) pay[k] = (const uint8_t *)bytes.bytes + [offsets[k] unsignedLongValue];
    req.fc_count = n; req.fc_indices = idx; req.fc_sizes = sz; req.fc_payloads = pay;
    const NSUInteger nv = varyings.count;
    NSMutableData *vk = [NSMutableData dataWithLength:(nv ? nv : 1) * sizeof(const char *)];
    NSMutableData *vl = [NSMutableData dataWithLength:(nv ? nv : 1) * sizeof(uint32_t)];
    NSArray *names = [varyings.allKeys sortedArrayUsingSelector:@selector(compare:)];
    for (NSUInteger i = 0; i < nv; i++) {
        ((const char **)vk.mutableBytes)[i] = [names[i] UTF8String];
        ((uint32_t *)vl.mutableBytes)[i] = [varyings[names[i]] unsignedIntValue];
    }
    req.varying_count = (uint32_t)nv; req.varying_keys = (const char *const *)vk.bytes; req.varying_locations = vl.bytes;
    const NSUInteger ns = samplers.count;
    NSMutableData *ss = [NSMutableData dataWithLength:(ns ? ns : 1) * sizeof(uint32_t)];
    NSMutableData *sw = [NSMutableData dataWithLength:(ns ? ns : 1) * 2 * sizeof(uint64_t)];
    NSUInteger at = 0;
    for (NSString *k in [samplers.allKeys sortedArrayUsingSelector:@selector(compare:)]) {
        NSArray *w = samplers[k];
        if (![w isKindOfClass:[NSArray class]] || w.count != 2) continue;
        ((uint32_t *)ss.mutableBytes)[at] = (uint32_t)k.integerValue;
        ((uint64_t *)sw.mutableBytes)[2 * at] = [w[0] unsignedLongLongValue];
        ((uint64_t *)sw.mutableBytes)[2 * at + 1] = [w[1] unsignedLongLongValue];
        at++;
    }
    if (at) req.flags |= NVMTL_AIR_NIR_SAMPLER_STATES;
    req.sampler_state_count = (uint32_t)at; req.sampler_state_slots = ss.bytes; req.sampler_state_words = sw.bytes;
    if (descriptors) {   /* read with NVMTL_AIR_NIR_DESCRIPTORS only */
        req.descriptor_buffers = descriptors->mask;
        memcpy(req.descriptor_elem_bits, descriptors->bits, sizeof req.descriptor_elem_bits);
        req.descriptor_store_guarded = descriptors->guarded;
    }
    if (tess) { req.tess_spacing = tess[0]; req.tess_order = tess[1]; }   /* read with NVMTL_AIR_NIR_TESS only */
    // round 30 (version 16): with the buffers kept by the frontend's own analysis, what the descriptor retry asked the
    // translator's module about is decided by the frontend too (NVMTL_AIR_NIR2_OWN_DOUBTS); a function of NVK's version
    // and the flags, both in the entry's key
    if ((req.flags & NVMTL_AIR_NIR_KEPT_SELF) && !(req.flags & (NVMTL_AIR_NIR_DESCRIPTORS | NVMTL_AIR_NIR_NO_ORACLE)) && g_air_nir_v16)
        req.flags2 |= NVMTL_AIR_NIR2_OWN_DOUBTS;
    if (a8) { req.flags |= NVMTL_AIR_NIR_A8_TARGETS; req.a8_targets = a8; }
    if (amp > 1) { req.flags |= NVMTL_AIR_NIR_AMPLIFIED; req.amplification_count = amp; }
    // round 13: the GL uniform buffer's slot for the GL uniform-buffer variant (nvmtl_air_nir_gl_variant)
    if (flags & NVMTL_AIR_NIR_GL_UNIFORM) req.gl_uniform_buffer = nvmtl_gl_uniform_index(f);
    // round 13: a kernel's stage-input layout (nvmtl_kernel_with_stage_in)
    if (f->_stageInWords.length >= 4 && g_air_nir_v11) {
        req.flags |= NVMTL_AIR_NIR_STAGE_IN; req.stage_in_words = f->_stageInWords.bytes;
        req.stage_in_count = (uint32_t)(f->_stageInWords.length / 4);
    }
    if (nvmtl_backend_proprietary()) { atomic_fetch_add(&nvmtl_backend.nir_requests, 1); return -1; }   /* never NIR on the proprietary backend */
    return pnvk_air_to_nir((void *)g_dev, &req, res);
}

// An entry in the shader cache and the memo (refusals included: the frontend is not asked about them again)
static void nvmtl_air_nir_store(NSString *path, NSString *memoKey, int32_t status, const struct nvmtl_air_nir_result *res,
                                const void *blob, size_t n)
{
    NSMutableData *e = [NSMutableData dataWithLength:nvmtl_air_nir_entry_size(n)];
    struct nvmtl_air_nir_result r = *res;
    r.reflection = NULL; r.reflection_size = 0;   /* only this process's pointer: the reflection has its own entry */
    r.no_oracle = NULL; r.no_oracle_size = 0;     /* round 26: the validation report is this process's own */
    nvmtl_air_nir_entry_pack(e.mutableBytes, status, &r, blob, n);
    if (memoKey) [nvmtl_memo() setObject:e forKey:memoKey cost:e.length];
    if (!path) return;
    NSString *file = [path copy];
    nvmtl_cache_io(^{ (void)nvmtl_cache_write(file, e); });
}

// 0 and the kernel's NIR in *nir (the caller owns it) with its result in *res, or -1 and why the road does not take it.
// *path and *memoKey name its cache entry, for a refusal found later (NVK would not make the pipeline).
// A render stage (varyings non-nil) adds its stage, its varyings and what else keys it (stageKey) to the entry's key.
// The shader-cache entry of f's NIR translated with these flags, size, lengths, varyings and sampler states
// The shader-cache entry of f's NIR translated with these flags, size, lengths, varyings and sampler states, and the key's
// JSON (round 13: the warm-up records it)
static void nvmtl_air_nir_key_t(NVMTLFunction *f, NSDictionary *tgLen, uint32_t flags, const uint32_t local[3], NSDictionary *varyings,
                                NSDictionary *stageKey, NSDictionary *samplers, const struct nvmtl_air_nir_kept *descriptors,
                                NSString **path, NSString **memoKey, NSData **tailOut)
{
    *path = nil; *memoKey = nil;
    if (tailOut) *tailOut = nil;
    NVMTLAirDigest *ad = nvmtl_air_state(f->_air);
    NSMutableDictionary *k = [@{ @"abi": @8, @"entry": f->_fname ?: @"", @"constants": f->_fc ?: @{}, @"threadgroup": tgLen ?: @{},
                         @"size": @[ @(local[0]), @(local[1]), @(local[2]) ], @"flags": @(flags), @"ids": g_air_nir_ids ?: @"" } mutableCopy];
    if (varyings) { k[@"varyings"] = varyings; [k addEntriesFromDictionary:stageKey ?: @{}]; }
    if (f->_stageInWords.length) k[@"stage_in"] = [f->_stageInWords base64EncodedStringWithOptions:0];   // round 13
    if (samplers.count) k[@"samplers"] = samplers;
    if ((flags & NVMTL_AIR_NIR_DESCRIPTORS) && descriptors) {
        NSMutableArray *b = [NSMutableArray arrayWithCapacity:32];
        for (int i = 0; i < 32; i++) [b addObject:@(descriptors->bits[i])];
        k[@"descriptors"] = @(descriptors->mask); k[@"descriptor_bits"] = b; k[@"descriptor_guarded"] = @(descriptors->guarded);
    }
    NSData *tail = [NSJSONSerialization dataWithJSONObject:k options:NSJSONWritingSortedKeys error:NULL];
    if (ad && tail) {
        *path = nvmtl_roadcache_path_air(ad, tail, @"nir1");   // round 30: the road's own tag
        *memoKey = *path ?: nvmtl_roadcache_memo_key_air(ad, tail, @"nir1");
    }
    if (tailOut) *tailOut = tail;
}
static void nvmtl_air_nir_key(NVMTLFunction *f, NSDictionary *tgLen, uint32_t flags, const uint32_t local[3], NSDictionary *varyings,
                              NSDictionary *stageKey, NSDictionary *samplers, const struct nvmtl_air_nir_kept *descriptors,
                              NSString **path, NSString **memoKey)
{
    nvmtl_air_nir_key_t(f, tgLen, flags, local, varyings, stageKey, samplers, descriptors, path, memoKey, NULL);
}

// ---- round 13: the function-constant warm-up on the road ------------------------------------------------------------
//
// The road's entries of a function made with constants (the frontend's NIR of a pipeline's stage, nir1, and its
// reflection, nrf1) are recorded beside the cache when making one took NVMTL_FCWARM_RECORD_MS or more (.nirwarm.v1:
// the AIR text's digest, the entry's kind and its key as it was made), as the SPIR-V road records its slow sets
// (.fcwarm.v1). The first time a process asks the road for an entry of that AIR text, every recorded sibling whose
// entry is not on disk is made in the background, on the SPIR-V warm-up's workers and queue, by the same code from the
// same key (the frontend's request rebuilt from it, with this NVK's and LLVM's identity), so its entry is the one a live
// miss would write. A caller finds that entry, or joins a sibling a worker is making (at most NVMTL_FCWARM_JOIN_MS), or
// takes over one no worker has started, exactly as the SPIR-V road's caller does (nvmtl_fcwarm_take_or_join). A function
// the road does not take has its SPIR-V warmed as before; the road's descriptor retry, which asks the translator only
// for the buffers its module keeps, warms no SPIR-V (g_fcwarm_quiet).
static _Thread_local int g_nirwarm_job;   // inside a warm-up job: no kick and no join (the job's own entry)
// round 13: the crash markers (below, nvmtl_compile_mark): a warm-up job is made behind one too
static void nvmtl_compile_id(NVMTLFunction *a, NVMTLFunction *b, char out[33]);
static int nvmtl_compile_left(const char *id, const char *road, char *who, size_t wn);
static void nvmtl_compile_mark(const char *id, const char *road, const char *what, char path[PATH_MAX]);
static void nvmtl_compile_unmark(char path[PATH_MAX]);
static NSMutableSet<NSString *> *gNirWarmRecorded, *gNirWarmKicked, *gNirWarmMade;   // under gFcWarmLock
static _Atomic unsigned long gNirWarmQueued, gNirWarmHits;
static NSString *nvmtl_nirwarm_records_path(void) {
    NSString *d = nvmtl_spvcache_dir();
    return d ? [d stringByAppendingPathComponent:@".nirwarm.v1"] : nil;   // a dot name, as .fcwarm.v1
}
static void nvmtl_nirwarm_load_locked(NSString *file) {
    if (gNirWarmRecorded) return;
    gNirWarmRecorded = [NSMutableSet set]; gNirWarmKicked = [NSMutableSet set]; gNirWarmMade = [NSMutableSet set];
    NSString *text = file ? [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:NULL] : nil;
    for (NSString *line in [text componentsSeparatedByString:@"\n"])
        if (line.length > 70 && [line characterAtIndex:64] == ' ' && [line characterAtIndex:69] == ' ' &&
            gNirWarmRecorded.count < NVMTL_FCWARM_MAX_RECORDS)
            [gNirWarmRecorded addObject:line];
}
// "<airhex> nir1|nrf1 <base64 key>", once per entry, appended on the cache-io queue
static void nvmtl_nirwarm_record(NVMTLAirDigest *ad, NSString *kind, NSData *tail) {
    NSString *file = nvmtl_nirwarm_records_path();
    if (!file || !ad || !tail || !nvmtl_fcwarm_on()) return;
    NSString *line = [NSString stringWithFormat:@"%@ %@ %@", nvmtl_fcwarm_air_hex(ad), kind, [tail base64EncodedStringWithOptions:0]];
    os_unfair_lock_lock(&gFcWarmLock);
    nvmtl_nirwarm_load_locked(file);
    const BOOL fresh = ![gNirWarmRecorded containsObject:line] && gNirWarmRecorded.count < NVMTL_FCWARM_MAX_RECORDS;
    if (fresh) [gNirWarmRecorded addObject:line];
    os_unfair_lock_unlock(&gFcWarmLock);
    if (!fresh) return;
    NSData *append = [[line stringByAppendingString:@"\n"] dataUsingEncoding:NSUTF8StringEncoding];
    nvmtl_cache_io(^{
        int fd = open(file.fileSystemRepresentation, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0644);
        if (fd < 0) return;
        if (write(fd, append.bytes, append.length) != (ssize_t)append.length) nvlog("air-nir warm-up: record write failed: %s", strerror(errno));
        close(fd);
    });
}
// an entry the background made in this process, found by a caller
static void nvmtl_nirwarm_note_hit(NSString *path, NVMTLFunction *f, const char *kind) {
    os_unfair_lock_lock(&gFcWarmLock);
    const BOOL made = [gNirWarmMade containsObject:path];
    if (made) [gNirWarmMade removeObject:path];
    os_unfair_lock_unlock(&gFcWarmLock);
    if (made) nvlog("air-nir warm-up: HIT %s %s made in the background [%lu so far]", kind, f->_fname.UTF8String ?: "?",
                    atomic_fetch_add(&gNirWarmHits, 1) + 1);
}
static void nvmtl_nirwarm_kick(NVMTLFunction *f, NSString *mine);

static int nvmtl_air_nir_shader_with(NVMTLFunction *f, NSDictionary *tgLen, uint32_t flags, const uint32_t local[3],
                                     NSDictionary *varyings, NSDictionary *stageKey, NSDictionary *samplers,
                                     const struct nvmtl_air_nir_kept *descriptors,
                                     struct nvmtl_air_nir_result *res, void **nir, NSString **why,
                                     NSString **path, NSString **memoKey, BOOL *hit)
{
    *nir = NULL; *path = nil; *memoKey = nil; *hit = NO;
    NSData *tail = nil;
    nvmtl_air_nir_key_t(f, tgLen, flags, local, varyings, stageKey, samplers, descriptors, path, memoKey, &tail);
    const BOOL warm = f->_fc.count && !g_nirwarm_job;   // round 13: the warm-up of a function made with constants
    if (warm) nvmtl_nirwarm_kick(f, *path);
    NSData *e = *memoKey ? [nvmtl_memo() objectForKey:*memoKey] : nil;
    if (!e) e = nvmtl_cache_read(*path);
    if (!e && warm && *path && nvmtl_fcwarm_take_or_join(*path)) {
        e = *memoKey ? [nvmtl_memo() objectForKey:*memoKey] : nil;
        if (!e) e = nvmtl_cache_read(*path);
    }
    if (e && warm && *path) nvmtl_nirwarm_note_hit(*path, f, "nir1");
    int32_t status = 0; const uint8_t *blob = NULL; size_t bn = 0;
    if (e && !nvmtl_air_nir_entry_unpack(e.bytes, e.length, &status, res, &blob, &bn)) {
        res->reflection = NULL; res->reflection_size = 0;   /* a pointer of the process that wrote the entry */
        if (status != NVMTL_AIR_NIR_OK) { *why = @(res->message[0] ? res->message : "refused before"); if (*memoKey) [nvmtl_memo() setObject:e forKey:*memoKey cost:e.length]; return -1; }
        *nir = pnvk_air_nir_deserialize((void *)g_dev, blob, bn);
        if (*nir) {
            *hit = YES;
            if (*memoKey) [nvmtl_memo() setObject:e forKey:*memoKey cost:e.length];
            nvmtl_cache_touch(*path);
            return 0;
        }
        nvlog("air-nir: a cached shader of %s does not read back - translated again", f->_fname.UTF8String ?: "?");
    }
    // a post-tessellation vertex stage's spacing and vertex order are in its key (stageKey "tess")
    NSArray *tk = [stageKey[@"tess"] isKindOfClass:[NSArray class]] && [stageKey[@"tess"] count] == 2 ? stageKey[@"tess"] : nil;
    const uint32_t tess[2] = { [tk[0] unsignedIntValue], [tk[1] unsignedIntValue] };
    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    // an A8Unorm target's fragment stage: its mask is in its key (stageKey "a8"), round 13
    const uint32_t a8 = [stageKey[@"a8"] isKindOfClass:[NSNumber class]] ? [stageKey[@"a8"] unsignedIntValue] : 0;
    // round 19: an amplified pipeline's stage: its count is in its key (stageKey "amp")
    const uint32_t amp = [stageKey[@"amp"] isKindOfClass:[NSNumber class]] ? [stageKey[@"amp"] unsignedIntValue] : 0;
    const int st = nvmtl_air_nir_translate(f, tgLen, flags, local, varyings, samplers, descriptors, tk ? tess : NULL, a8, amp, res);
    if (warm && clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - t0 >= nvmtl_fcwarm_record_ns())
        nvmtl_nirwarm_record(nvmtl_air_state(f->_air), @"nir1", tail);
    if (st != NVMTL_AIR_NIR_OK) {
        *why = @(res->message[0] ? res->message : "the frontend said no");
        if (st == NVMTL_AIR_NIR_UNSUPPORTED || st == NVMTL_AIR_NIR_BAD_AIR) nvmtl_air_nir_store(*path, *memoKey, st, res, NULL, 0);
        if (res->nir) pnvk_air_nir_free(res->nir);
        return -1;
    }
    *nir = res->nir; res->nir = NULL;
    void *data = NULL; size_t n = 0;
    if (!pnvk_air_nir_serialize(*nir, &data, &n) && data && n) nvmtl_air_nir_store(*path, *memoKey, NVMTL_AIR_NIR_OK, res, data, n);
    free(data);
    return 0;
}

// Round 26: the experimental mode, development plugins only (a release plugin ignores the switch). Round 29 (Isaac's
// choice of 2026-12-02): production makes such a function too (nvmtl_air_nir_no_oracle_retry below, every build): the
// same decisions (every buffer at its address by Metal's contract, textures and samplers from the metadata) and the
// checks cheap enough at run time (the access checker and the bindings held to the ABI; a failed check refuses it, and
// the SPIR-V road makes it as before); the switch now adds the development's full validation (nir_validate after each
// stage, NVMTL_AIR_NIR_VALIDATE) and the report file. With NVMTL_AIR_NIR_NO_ORACLE=1, a function the translator cannot judge
// (the descriptor retry finds no lowered module of it: the translator refuses or errs, so there is no oracle of its
// buffers and no SPIR-V pipeline) is asked once more with NVMTL_AIR_NIR_NO_ORACLE: the frontend reads every buffer at
// its address by Metal's contract, writes each decision with its reason and validates what it made without an oracle
// (nir_validate after each stage, every memory access held to the AIR); a check that fails refuses it there. The
// pipeline is NAK's compile of it, as any. The log says it was made so, and the report is kept beside the driver's log
// (air-nir-no-oracle.jsonl in the plugin's shader-cache folder) for tools/air-nir/no-oracle.
static int nvmtl_air_nir_no_oracle_on(void)
{
#if NVMTL_RELEASE
    return 0;
#else
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_AIR_NIR_NO_ORACLE"); on = e && e[0] == '1'; }
    return on && g_air_nir_v15;
#endif
}

static void nvmtl_air_nir_no_oracle_keep(NVMTLFunction *f, const struct nvmtl_air_nir_result *res)
{
    if (!nvmtl_air_nir_no_oracle_on() || !res->no_oracle || !res->no_oracle_size) return;
    NSString *dir = nvmtl_spvcache_dir();
    if (!dir) return;
    static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
    os_unfair_lock_lock(&lock);
    FILE *fp = fopen([dir stringByAppendingPathComponent:@"air-nir-no-oracle.jsonl"].fileSystemRepresentation, "a");
    if (fp) { fwrite(res->no_oracle, 1, res->no_oracle_size, fp); fputc('\n', fp); fclose(fp); }
    os_unfair_lock_unlock(&lock);
    (void)f;
}

// The experimental mode's request (no descriptor, every buffer at its address, validated without an oracle), its report
// kept and its verdict logged; rc as nvmtl_air_nir_shader_with's
static int nvmtl_air_nir_no_oracle_retry(NVMTLFunction *f, NSDictionary *tgLen, uint32_t flags, const uint32_t local[3],
                                         NSDictionary *varyings, NSDictionary *stageKey, NSDictionary *samplers,
                                         struct nvmtl_air_nir_result *res, void **nir, NSString **why, NSString **path,
                                         NSString **memoKey, BOOL *hit)
{
    NSString *first = *why;
    const BOOL dev = nvmtl_air_nir_no_oracle_on();   /* round 29: the development's full validation and its report file */
    const int rc = nvmtl_air_nir_shader_with(f, tgLen, flags | NVMTL_AIR_NIR_NO_ORACLE | (dev ? NVMTL_AIR_NIR_VALIDATE : 0), local,
                                             varyings, stageKey, samplers, NULL, res, nir, why, path, memoKey, hit);
    if (!*hit) nvmtl_air_nir_no_oracle_keep(f, res);
    const char *rep = res->no_oracle ? res->no_oracle : "";
    if (rc == 0 && dev)
        nvmtl_air_nir_line("air-nir: %s %s made WITHOUT AN ORACLE (development switch NVMTL_AIR_NIR_NO_ORACLE=1): every buffer "
                           "read at its address by Metal's contract, buffers %#x, validation %s%s", varyings ? "stage" : "kernel",
                           f->_fname.UTF8String ?: "?", res->buffer_mask,
                           *hit ? "as made before (from the shader cache)" : strstr(rep, "\"pass\":true") ? "passed" : "NOT PASSED",
                           *hit ? "" : " (air-nir-no-oracle.jsonl)");
    else if (rc == 0) {
        /* round 29: production, once per function, at the system log's default level in a release too (as the SPIR-V
         * road's notice): which function took the road without an oracle */
        static NSMutableSet *said; static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
        os_unfair_lock_lock(&lock);
        if (!said) said = [NSMutableSet new];
        const BOOL firstTime = said.count < 1024 && f->_fname && ![said containsObject:f->_fname];
        if (firstTime) [said addObject:f->_fname];
        os_unfair_lock_unlock(&lock);
        if (firstTime)
            nvlog_notice("AIR to NIR made %s %s without an oracle in %s: every buffer at its address by Metal's contract (%s), "
                         "the access and binding checks %s", varyings ? "stage" : "kernel",
                         f->_fname.UTF8String ?: "?", getprogname() ?: "?",
                         g_air_nir_v16 ? "a pointer into a buffer it indexes with data is used as a value, an address no storage-"
                                         "buffer descriptor holds; the translator is not asked"
                                       : "the translator keeps no lowered module of it",
                         *hit ? "passed when it was made" : "passed");
    } else
        *why = [NSString stringWithFormat:@"%@; without an oracle%s too: %@", first ?: @"", dev ? " (NVMTL_AIR_NIR_NO_ORACLE=1)" : "",
                *why ?: @"?"];
    free(res->no_oracle);
    res->no_oracle = NULL;
    res->no_oracle_size = 0;
    return rc;
}

// The frontend's shader of f, through the shader cache. A function that indexes a buffer with a value read from memory
// is refused at first with the buffers it so indexes (descriptor_wanted): the translator keeps some of them as
// bounds-checked storage-buffer descriptors, and only its module says which. That module is made (nvmtl_function_spirv),
// lowered as the SPIR-V road's pipeline lowers it (nvmtl_vk_descriptor_buffers), and the frontend asked again with the
// buffers it keeps (NVMTL_AIR_NIR_DESCRIPTORS), which it then reads through those descriptors at the same bindings.
// *kept8 (when given): the buffers it so reads whose elements in that module are 64-bit or of mixed widths, which the
// pipeline binds only at offsets that are multiples of 8 (nvk_pipeline.kept8, as the SPIR-V road's pipeline of the module).
static int nvmtl_air_nir_shader(NVMTLFunction *f, NSDictionary *tgLen, uint32_t extra, const uint32_t local[3],
                                NSDictionary *varyings, NSDictionary *stageKey, NSDictionary *samplers,
                                struct nvmtl_air_nir_result *res, void **nir, NSString **why,
                                NSString **path, NSString **memoKey, BOOL *hit, uint32_t *kept8)
{
    if (kept8) *kept8 = 0;
    const uint32_t flags = nvmtl_air_nir_flags(extra, varyings != nil);
    int rc = nvmtl_air_nir_shader_with(f, tgLen, flags, local, varyings, stageKey, samplers, NULL, res, nir, why, path, memoKey, hit);
    // version 10: the frontend kept buffers it was sure the translator keeps, every one 32-bit words (kept8 stays 0);
    // round 24: an NVK of this round decides them by its own analysis, every buffer it indexes with data kept (bounds-
    // checked) unless the ported rules prove the translator does not keep it: no descriptor retry
    if (rc == 0 && (res->resource_flags & NVMTL_AIR_NIR_RES_KEPT_SELF) && g_air_nir_v16 && kept8)
        *kept8 = res->descriptor_kept8;   // round 30: the frontend's own form's 64-bit buffers, bound at multiples of 8
    if (rc == 0 && (res->resource_flags & NVMTL_AIR_NIR_RES_KEPT_SELF) && !*hit) {
        static _Atomic unsigned saidSelf;
        if (atomic_fetch_add(&saidSelf, 1) < 64)
            nvlog("air-nir: %s indexes buffer(s) with values read from memory; the frontend keeps %#x as storage-buffer "
                  "descriptors by its own reading of the AIR, without the translator's module", f->_fname.UTF8String ?: "?",
                  res->descriptor_mask);
        // round 30: the element form the frontend chose where the translator's module was asked before, with its reason
        static _Atomic unsigned saidOwn;
        if (g_air_nir_v16 && res->descriptor_own && atomic_fetch_add(&saidOwn, 1) < 64)
            nvlog("air-nir: %s reads buffer(s) %#x kept by the frontend's own analysis as 64-bit values or stores to them: "
                  "their element form is the frontend's own, by Metal's buffer contract (a buffer is its address and its length "
                  "in bytes; Metal has no element form): every access read and written as itself, bounds-checked whole, a store "
                  "at an offset past 4 GiB dropped; %#x bound only at offsets that are multiples of 8 (64-bit accesses); the "
                  "translator's module is not asked", f->_fname.UTF8String ?: "?", res->descriptor_own, res->descriptor_kept8);
    }
    if (rc == 0 || !g_air_nir_v7 || res->size < offsetof(struct nvmtl_air_nir_result, descriptor_wanted) + sizeof res->descriptor_wanted ||
        !res->descriptor_wanted)
        return rc;
    // round 30 (version 16, NVMTL_AIR_NIR2_OWN_DOUBTS): the frontend decided what this retry asked; a pointer into a buffer
    // it keeps, used as a value, is an address (NVMTL_AIR_NIR_RES_ADDRESSES): asked again with every buffer read at its
    // address by Metal's contract (the mode production took after the translator found no oracle, round 29), and the
    // translator is not asked. Anything else it refuses for its own reason.
    if (g_air_nir_v16 && (flags & NVMTL_AIR_NIR_KEPT_SELF)) {
        if ((res->resource_flags & NVMTL_AIR_NIR_RES_ADDRESSES) && g_air_nir_v15) {
            *why = [NSString stringWithFormat:@"%@; by Metal's contract its buffers are read at their addresses", *why ?: @""];
            return nvmtl_air_nir_no_oracle_retry(f, tgLen, flags, local, varyings, stageKey, samplers, res, nir, why, path, memoKey, hit);
        }
        return rc;
    }
    const uint32_t wanted = res->descriptor_wanted;
    // round 29: the measure (NVMTL_AIR_NIR_NO_TRANSLATOR=1, development plugins): the retry asks the translator's module
    if (nvmtl_ntx_blocked(NVMTL_NTX_DESCRIPTORS, f->_stage, f->_fname,
                          [NSString stringWithFormat:@"buffers %#x indexed with data, not decided by the frontend: %@", wanted, *why ?: @"?"], f->_air)) {
        *why = [NSString stringWithFormat:@"%@; %@", *why ?: @"", NVMTL_NTX_REFUSAL];
        return -1;
    }
    extern int nvmtl_vk_descriptor_forms(const void *spv, size_t n, int render, uint32_t *mask, uint8_t bits[32], uint32_t *guarded);
    const int quiet = g_fcwarm_quiet; g_fcwarm_quiet = 1;   // round 13: the road takes f; its siblings' SPIR-V is not warmed for this
    NSData *spv = nvmtl_function_spirv(f, "the AIR-to-NIR road reads the buffers the translator's module keeps as descriptors");
    g_fcwarm_quiet = quiet;
    struct nvmtl_air_nir_kept kept; memset(&kept, 0, sizeof kept);
    if (!spv || nvmtl_vk_descriptor_forms(spv.bytes, spv.length, varyings != nil, &kept.mask, kept.bits, &kept.guarded)) {
        if (g_air_nir_v15) {   // round 26: no oracle (no module): the experimental mode; round 29: production's too
            *why = [NSString stringWithFormat:@"%@; the translator's module %s", *why ?: @"", spv ? "does not lower" : "was not made"];
            return nvmtl_air_nir_no_oracle_retry(f, tgLen, flags, local, varyings, stageKey, samplers, res, nir, why, path, memoKey, hit);
        }
        *why = [NSString stringWithFormat:@"%@; the translator's module, which says which of them it keeps as descriptors, %s",
                *why ?: @"", spv ? "is not one the plugin's lowering takes" : "was not made"];
        return -1;
    }
    extern _Thread_local int g_nvmtl_lowering_refused;
    const int as_is = g_nvmtl_lowering_refused;   // round 26: the module read is the translator's as it was, not lowered
    rc = nvmtl_air_nir_shader_with(f, tgLen, flags | NVMTL_AIR_NIR_DESCRIPTORS, local, varyings, stageKey, samplers, &kept, res, nir,
                                   why, path, memoKey, hit);
    // round 26: the translator's address lowering refused its module, which the SPIR-V road then runs as it was: no lowered
    // module says which buffers are kept (no oracle); refused with those buffers, the experimental mode makes it instead
    // (round 29: in production too, with its run-time checks)
    if (rc != 0 && as_is && g_air_nir_v15)
        return nvmtl_air_nir_no_oracle_retry(f, tgLen, flags, local, varyings, stageKey, samplers, res, nir, why, path, memoKey, hit);
    extern uint32_t nvmtl_vk_kept8_of(const uint8_t bits[32], uint32_t mask);
    if (rc == 0 && kept8) *kept8 = nvmtl_vk_kept8_of(kept.bits, kept.mask);
    static _Atomic unsigned said;
    if (rc == 0 && !*hit && atomic_fetch_add(&said, 1) < 64)
        nvlog("air-nir: %s indexes buffer(s) %#x with values read from memory; the translator's module keeps %#x as storage-buffer "
              "descriptors, which it reads through them (bounds-checked in a render pipeline)", f->_fname.UTF8String ?: "?", wanted, kept.mask);
    return rc;
}

// The constexpr-sampler slots the translator's reflection gives the function (the ones the dispatch binds), or -1; and
// with words, each one's AIR state words as reflection read them (raw_words), for the comparison with the frontend's
static int nvmtl_air_nir_reflected_statics_w(NVMTLFunction *f, uint32_t slots[32], uint64_t (*words)[2], unsigned *n)
{
    *n = 0;
    NSDictionary *refl = nvmtl_function_reflection(f);   /* the frontend's for a function made without the translator */
    NSArray *all = [refl isKindOfClass:[NSDictionary class]] ? refl[@"bindings"] : nil;
    if (![all isKindOfClass:[NSArray class]]) return -1;
    for (NSDictionary *b in all) {
        if (![b isKindOfClass:[NSDictionary class]] || ![b[@"kind"] isEqual:@"StaticSampler"]) continue;
        NSNumber *slot = b[@"metal_index"];
        if (![slot isKindOfClass:[NSNumber class]] || *n >= 32) return -1;
        if (words) {
            NSDictionary *st = [b[@"static_sampler"] isKindOfClass:[NSDictionary class]] ? b[@"static_sampler"] : nil;
            NSArray *raw = [st[@"raw_words"] isKindOfClass:[NSArray class]] ? st[@"raw_words"] : nil;
            words[*n][0] = raw.count == 2 && [raw[0] isKindOfClass:[NSNumber class]] ? [raw[0] unsignedLongLongValue] : ~0ull;
            words[*n][1] = raw.count == 2 && [raw[1] isKindOfClass:[NSNumber class]] ? [raw[1] unsignedLongLongValue] : ~0ull;
        }
        slots[(*n)++] = slot.unsignedIntValue;
    }
    return 0;
}
static int nvmtl_air_nir_reflected_statics(NVMTLFunction *f, uint32_t slots[32], unsigned *n)
{
    return nvmtl_air_nir_reflected_statics_w(f, slots, NULL, n);
}

// The constexpr samplers' state words the frontend read against reflection's, slot by slot: logged once per function,
// whether they agree or not (the plugin binds reflection's state either way). 0 when they all agree.
static int nvmtl_air_nir_statics_compare(NVMTLFunction *f, const struct nvmtl_air_nir_result *res)
{
    uint32_t slots[32]; uint64_t words[32][2]; unsigned n = 0;
    if (!res->static_sampler_count || nvmtl_air_nir_reflected_statics_w(f, slots, words, &n)) return 0;
    char line[512]; size_t at = 0; int differ = 0;
    for (unsigned k = 0; k < res->static_sampler_count && k < 32; k++) {
        unsigned j = 0;
        while (j < n && slots[j] != res->static_samplers[k].slot) j++;
        const int same = j < n && words[j][0] == res->static_samplers[k].words[0] && words[j][1] == res->static_samplers[k].words[1];
        differ |= !same;
        if (at < sizeof line - 1)
            at += (size_t)snprintf(line + at, sizeof line - at, " slot %u %s", res->static_samplers[k].slot, same ? "same" : "DIFFERENT");
        if (!same && at < sizeof line - 1)
            at += (size_t)snprintf(line + at, sizeof line - at, " (frontend %#llx %#llx, reflection %#llx %#llx)",
                                   (unsigned long long)res->static_samplers[k].words[0], (unsigned long long)res->static_samplers[k].words[1],
                                   j < n ? (unsigned long long)words[j][0] : 0ull, j < n ? (unsigned long long)words[j][1] : 0ull);
    }
    static NSMutableSet *said; static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
    os_unfair_lock_lock(&lock);
    if (!said) said = [NSMutableSet new];
    const BOOL first = said.count < 1024 && ![said containsObject:f->_fname ?: @"?"];
    if (first) [said addObject:f->_fname ?: @"?"];
    os_unfair_lock_unlock(&lock);
    if (first) nvmtl_air_nir_line("air-nir: %s: constexpr sampler state words against the translator's reflection:%s", f->_fname.UTF8String ?: "?", line);
    return differ;
}

// A pipeline state of the kernel on the road, translated with tgLen (nil: none), or nil and why not
// (no autorelease pool of its own: *why is autoreleased, and must outlive this function)

// ---- round 13: a crash while a pipeline is made, in any process ----------------------------------------------------
//
// Every pipeline the plugin makes is made behind a marker file, written before and removed after: on the road the
// frontend's translation of its functions (their reflection at newFunctionWithName: too) and NVK's compile of the NIR;
// on the SPIR-V road the translation the pipeline needs and NVK's compile of the SPIR-V. A marker is named by this
// plugin build, the pipeline (its functions' AIR, entries and constants: nvmtl_compile_id), the road, this boot and the
// process (.airnir-compile/ in the shader-cache folder, so a sandboxed app has its own). A marker whose process is gone
// was left by a process that died while it made that pipeline: the System Information crash in NAK on 3.0.29 was one,
// and an ordinary app would have crashed the same way at every launch. From then on, in every process of this build
// that shares the folder, a pipeline whose road marker was left takes the SPIR-V road, and one whose SPIR-V marker was
// left takes the road where the road takes it (as it would anyway); each says so in the log. The markers of other
// builds are removed. Test hook (development plugins only): NVK_FAULT_INJECT=compile:<text> ends the process with SIGKILL
// right after it sets a marker whose description holds text (tools/air-nir/crash-run.sh); NVK ignores the mode.
static NSString *nvmtl_compile_dir(void)
{
    static NSString *dir; static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString *d = nvmtl_spvcache_dir();
        if (!d) return;
        d = [d stringByAppendingPathComponent:@".airnir-compile"];
        if (mkdir(d.fileSystemRepresentation, 0755) != 0 && errno != EEXIST) return;
        dir = d;
    });
    return dir;
}
// this plugin build (its image UUID), this boot (kern.boottime): the markers' names
static const char *nvmtl_compile_build(void)
{
    static char build[33]; static dispatch_once_t once;
    dispatch_once(&once, ^{
        char u[33] = "unknown";
        nvmtl_air_nir_image_uuid((const void *)&nvmtl_compile_build, u);
        unsigned char h[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(u, (CC_LONG)strlen(u), h);
        for (int i = 0; i < 8; i++) snprintf(build + 2 * i, 3, "%02x", h[i]);
        NSString *dir = nvmtl_compile_dir(); NSString *keep = @(build);
        if (dir) nvmtl_cache_io(^{   // the markers of other builds
            DIR *dh = opendir(dir.fileSystemRepresentation); if (!dh) return;
            for (struct dirent *de; (de = readdir(dh));)
                if (de->d_name[0] != '.' && strncmp(de->d_name, keep.UTF8String, 16))
                    (void)unlink([dir stringByAppendingPathComponent:@(de->d_name)].fileSystemRepresentation);
            closedir(dh);
        });
    });
    return build;
}
static long long nvmtl_compile_boot(void)
{
    static long long sec = -1;
    if (sec < 0) { struct timeval tv = { 0 }; size_t n = sizeof tv; sec = sysctlbyname("kern.boottime", &tv, &n, NULL, 0) == 0 ? (long long)tv.tv_sec : 0; }
    return sec;
}
// The pipeline's identity: each function's AIR digest, entry and constants (b nil for a kernel or one function)
static void nvmtl_compile_id(NVMTLFunction *a, NVMTLFunction *b, char out[33])
{
    CC_SHA256_CTX c; CC_SHA256_Init(&c);
    for (int i = 0; i < 2; i++) {
        NVMTLFunction *f = i ? b : a;
        if (!f) { CC_SHA256_Update(&c, "-", 1); continue; }
        NVMTLAirDigest *ad = f->_air ? nvmtl_air_state(f->_air) : nil;
        NSString *hex = ad ? nvmtl_fcwarm_air_hex(ad) : @"no-air";
        NSData *fc = [NSJSONSerialization dataWithJSONObject:f->_fc ?: @{} options:NSJSONWritingSortedKeys error:NULL];
        const char *h = hex.UTF8String ?: "", *n = f->_fname.UTF8String ?: "";
        CC_SHA256_Update(&c, h, (CC_LONG)strlen(h)); CC_SHA256_Update(&c, "\n", 1);
        CC_SHA256_Update(&c, n, (CC_LONG)strlen(n)); CC_SHA256_Update(&c, "\n", 1);
        if (fc) CC_SHA256_Update(&c, fc.bytes, (CC_LONG)fc.length);
        CC_SHA256_Update(&c, "\n", 1);
    }
    unsigned char h[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_Final(h, &c);
    for (int i = 0; i < 16; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}
// 1 when a marker of this pipeline on this road was left by a process that is gone (its first line in who)
static int nvmtl_compile_left(const char *id, const char *road, char *who, size_t wn)
{
    NSString *dir = nvmtl_compile_dir();
    if (!dir) return 0;
    char pre[96]; const int pn = snprintf(pre, sizeof pre, "%s-%s.%s.", nvmtl_compile_build(), id, road);
    DIR *dh = opendir(dir.fileSystemRepresentation); if (!dh) return 0;
    int left = 0;
    for (struct dirent *de; !left && (de = readdir(dh));) {
        if (strncmp(de->d_name, pre, (size_t)pn)) continue;
        long long boot = 0; int pid = 0;
        if (sscanf(de->d_name + pn, "%lld.%d", &boot, &pid) != 2) continue;
        if (boot == nvmtl_compile_boot() && (pid == getpid() || kill(pid, 0) == 0 || errno != ESRCH)) continue;   // still making it
        left = 1;
        if (who && wn) {
            who[0] = 0;
            const int fd = open([dir stringByAppendingPathComponent:@(de->d_name)].fileSystemRepresentation, O_RDONLY | O_CLOEXEC);
            if (fd >= 0) { const ssize_t r = read(fd, who, wn - 1); close(fd); who[r > 0 ? r : 0] = 0; who[strcspn(who, "\n")] = 0; }
        }
    }
    closedir(dh);
    return left;
}
// Sets the marker (path for nvmtl_compile_unmark; "" when none could be written)
static void nvmtl_compile_mark(const char *id, const char *road, const char *what, char path[PATH_MAX])
{
    path[0] = 0;
    NSString *dir = nvmtl_compile_dir();
    if (!dir || snprintf(path, PATH_MAX, "%s/%s-%s.%s.%lld.%d", dir.fileSystemRepresentation, nvmtl_compile_build(), id, road,
                         nvmtl_compile_boot(), getpid()) >= PATH_MAX) { path[0] = 0; return; }
    const int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) { path[0] = 0; return; }
    char line[512]; const int n = snprintf(line, sizeof line, "%s pid %d made %s on the %s road at %ld\n", getprogname() ?: "?",
                                           getpid(), what, !strcmp(road, "nir") ? "AIR-to-NIR" : "SPIR-V", (long)time(NULL));
    (void)!write(fd, line, (size_t)MIN(n, (int)sizeof line - 1)); close(fd);
#if !NVMTL_RELEASE
    const char *e = getenv("NVK_FAULT_INJECT");
    if (e && !strncmp(e, "compile:", 8) && e[8] && strstr(what, e + 8)) {
        nvlog("air-nir: NVK_FAULT_INJECT=%s: this process ends now, leaving the marker of %s (%s)", e, what, path);
        kill(getpid(), SIGKILL);
    }
#endif
}
static void nvmtl_compile_unmark(char path[PATH_MAX])
{
    if (path[0]) (void)unlink(path);
    path[0] = 0;
}
// a pipeline left by a crash: said once per pipeline and road in the process
static void nvmtl_compile_said(const char *id, const char *road, const char *what, const char *who, const char *then)
{
    static NSMutableSet *said; static os_unfair_lock lk = OS_UNFAIR_LOCK_INIT;
    NSString *k = [NSString stringWithFormat:@"%s.%s", id, road];
    os_unfair_lock_lock(&lk);
    if (!said) said = [NSMutableSet set];
    const BOOL fresh = ![said containsObject:k];
    if (fresh) [said addObject:k];
    os_unfair_lock_unlock(&lk);
    if (fresh) nvlog_notice("air-nir: a process died while it made %s on the %s road (%s): %s", what,
                            !strcmp(road, "nir") ? "AIR-to-NIR" : "SPIR-V", who && *who ? who : "its marker was left", then);
}
// The SPIR-V road's markers (NVMTLDevice.m): 1 when the pipeline of a and b has a SPIR-V marker left (said once)
int nvmtl_compile_spv_mark(NVMTLFunction *a, NVMTLFunction *b, const char *what, char path[PATH_MAX])
{
    char id[33], who[256];
    nvmtl_compile_id(a, b, id);
    const int left = nvmtl_compile_left(id, "spv", who, sizeof who);
    if (left) nvmtl_compile_said(id, "spv", what, who, "the AIR-to-NIR road does not take it, so it is made on the SPIR-V road again");
    nvmtl_compile_mark(id, "spv", what, path);
    return left;
}
void nvmtl_compile_spv_unmark(char path[PATH_MAX]) { nvmtl_compile_unmark(path); }

static void nvmtl_compile_unmark_at(char (*p)[PATH_MAX]) { nvmtl_compile_unmark(*p); }
static NVMTLComputePipelineState *nvmtl_air_nir_make(NVMTLFunction *f, NSDictionary *tgLen, NSDictionary *samplers, NSString **why,
                                                     uint64_t *ns, uint32_t *refused_flags)
{
    if (refused_flags) *refused_flags = 0;
    // round 13: made behind the kernel's crash marker (nvmtl_compile_mark), removed on every way out; a kernel whose
    // marker a dead process left takes the SPIR-V road
    char cid[33], cwho[256];
    __attribute__((cleanup(nvmtl_compile_unmark_at))) char cmark[PATH_MAX];
    cmark[0] = 0;
    nvmtl_compile_id(f, nil, cid);
    NSString *cwhat = [NSString stringWithFormat:@"kernel %@", f->_fname ?: @"?"];
    if (nvmtl_compile_left(cid, "nir", cwho, sizeof cwho)) {
        nvmtl_compile_said(cid, "nir", cwhat.UTF8String, cwho, "it takes the SPIR-V road");
        *why = @"a process died while it made this kernel on the road (its crash marker was left): the SPIR-V road";
        return nil;
    }
    nvmtl_compile_mark(cid, "nir", cwhat.UTF8String, cmark);
    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    uint32_t local[3];
    nvmtl_air_nir_local(f, local);
    struct nvmtl_air_nir_result res; void *nir = NULL; NSString *path = nil, *memoKey = nil; BOOL hit = NO;
    uint32_t k8 = 0;
    if (nvmtl_air_nir_shader(f, tgLen, 0, local, nil, nil, samplers, &res, &nir, why, &path, &memoKey, &hit, &k8)) {
        // version 14 (round 24): a refusal at a void threadgroup argument with no length (NVMTL_AIR_NIR_RES_TG_UNSIZED)
        if (refused_flags && res.size >= offsetof(struct nvmtl_air_nir_result, resource_flags) + sizeof res.resource_flags)
            *refused_flags = res.resource_flags;
        return nil;
    }
    if (res.stage != NVMTL_AIR_NIR_STAGE_KERNEL) { pnvk_air_nir_free(nir); *why = @"it is not a kernel"; return nil; }
    if (res.static_sampler_count) {
        uint32_t slots[32]; unsigned n = 0;
        (void)nvmtl_air_nir_statics_compare(f, &res);
        if (nvmtl_air_nir_reflected_statics(f, slots, &n) || !nvmtl_air_nir_statics_match(&res, slots, n)) {
            pnvk_air_nir_free(nir);
            *why = @"its constexpr samplers would not sit at the slots the translator's reflection binds";
            return nil;
        }
    }
    nvmtl_air_nir_ws_arm();
    NVMTLComputePipelineState *ps = [NVMTLComputePipelineState new];
    if (nvmtl_vk_compute_pipeline_create_nir(nir, &res, local, &ps->_p)) {
        pnvk_air_nir_free(nir);
        struct nvmtl_air_nir_result no = res;
        snprintf(no.message, sizeof no.message, "NVK would not make a pipeline of its NIR");
        nvmtl_air_nir_store(path, memoKey, NVMTL_AN_NO_PIPELINE, &no, NULL, 0);
        *why = @(no.message);
        return nil;
    }
    ps->_p.kept8[0] = k8;
    ps->_p.nir_owner = (void *)CFBridgingRetain(@[ f, tgLen ?: @{}, samplers ?: @{} ]);
    ps->_function = f; ps->_road = 1; ps->_nirTg = tgLen.count ? [tgLen copy] : nil; ps->_attrT = nvmtl_air_max_tg(f);
    if (ns) *ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0;
    g_air_nir_hit = hit;
    return ps;
}

// ---- what the rest of the plugin calls -----------------------------------------------------------------------------

static NSDictionary *nvmtl_air_nir_sampler_words_all(NSDictionary *states, NSString **why);

// Whether newComputePipelineState asks the road for f; NO with *why left nil when the road is off for the process
BOOL nvmtl_air_nir_wanted(NVMTLFunction *f, BOOL replaced, NSString **why)
{
    if (g_air_nir_force_spirv || !f || !nvmtl_air_nir_on()) return NO;
    if (!f->_air.length) { *why = @"the function has no AIR"; return NO; }
    if (f->_spirvOnly) { *why = @"its AIR is the translator's rewrite (a stage-in kernel)"; return NO; }
    if (replaced || getenv("NVMTL_BDA_PROBE_FILE")) { *why = @"a replacement module is configured for it (NVMTL_BDA_PROBE_FILE)"; return NO; }
    NSData *sp = g_app_profile ? nvmtl_function_spirv(f, "the application profile reads it") : nil;
    if (g_app_profile && sp.length) {
        size_t en = 0; uint32_t *edited = nvmtl_app_profile_edit_module(g_app_profile, sp.bytes, sp.length, &en);
        if (edited) { free(edited); *why = @"the application profile edits its SPIR-V"; return NO; }
    }
    return YES;
}

NVMTLComputePipelineState *nvmtl_air_nir_pipeline(NVMTLFunction *f, NSDictionary *tgLen, NSString **why)
{
    return nvmtl_air_nir_make(f, tgLen, nil, why, NULL, NULL);
}

// Round 24: as nvmtl_air_nir_pipeline, and whether a refusal was a void threadgroup argument with no length
// (NVMTL_AIR_NIR_RES_TG_UNSIZED): the pipeline without lengths then takes the SPIR-V road, whose translator types the
// argument for its default length, and its threadgroup-memory variants, which carry the lengths, are asked of the road
// (nvmtl_air_nir_variant_sized)
NVMTLComputePipelineState *nvmtl_air_nir_pipeline_ex(NVMTLFunction *f, NSDictionary *tgLen, NSString **why, BOOL *unsized)
{
    uint32_t flags = 0;
    NVMTLComputePipelineState *ps = nvmtl_air_nir_make(f, tgLen, nil, why, NULL, &flags);
    if (unsized) *unsized = !ps && (flags & NVMTL_AIR_NIR_RES_TG_UNSIZED) != 0;
    return ps;
}

// The threadgroup-memory variant of a kernel on the road; nil (and *why) sends the variant to the SPIR-V road
NVMTLComputePipelineState *nvmtl_air_nir_variant(NVMTLComputePipelineState *ps, NSDictionary *samplers, NSDictionary *tgLen, NSString **why)
{
    if (!ps || ps->_road != 1 || !ps->_function) return nil;
    if (atomic_load_explicit(&g_air_nir_fallen, memory_order_acquire)) { *why = @"a GPU fault turned the road off in this process"; return nil; }
    NSDictionary *words = nil;
    if (samplers.count && !g_air_nir_v5) { *why = @"a pixel-coordinate sampler is bound and this NVK's frontend takes no sampler state (older than version 5)"; return nil; }
    if (samplers.count && !(words = nvmtl_air_nir_sampler_words_all(samplers, why))) return nil;
    if (!tgLen.count && !words.count) return nil;
    uint64_t ns = 0;
    NVMTLComputePipelineState *v = nvmtl_air_nir_make(ps->_function, tgLen, words, why, &ns, NULL);
    if (v) nvmtl_air_nir_note(ps->_function, 1, YES, nil, ns);
    return v;
}

// Round 24: the threadgroup-memory variant, on the road, of a kernel whose pipeline without lengths took the SPIR-V road
// only for a void threadgroup argument (ps->_roadTg); nil (and *why) sends the variant to the SPIR-V road as before
NVMTLComputePipelineState *nvmtl_air_nir_variant_sized(NVMTLComputePipelineState *ps, NSDictionary *samplers, NSDictionary *tgLen,
                                                       NSString **why)
{
    if (!ps || ps->_road == 1 || !ps->_roadTg || !ps->_function || !tgLen.count || !nvmtl_air_nir_on()) return nil;
    if (atomic_load_explicit(&g_air_nir_fallen, memory_order_acquire)) { *why = @"a GPU fault turned the road off in this process"; return nil; }
    NSDictionary *words = nil;
    if (samplers.count && !g_air_nir_v5) { *why = @"a pixel-coordinate sampler is bound and this NVK's frontend takes no sampler state (older than version 5)"; return nil; }
    if (samplers.count && !(words = nvmtl_air_nir_sampler_words_all(samplers, why))) return nil;
    uint64_t ns = 0;
    NVMTLComputePipelineState *v = nvmtl_air_nir_make(ps->_function, tgLen, words, why, &ns, NULL);
    if (v) {
        nvmtl_air_nir_note(ps->_function, 1, YES, nil, ns);
        nvmtl_air_nir_line("air-nir: kernel %s: its threadgroup-memory variant takes the road (its pipeline without lengths "
                           "took the SPIR-V road for a void threadgroup argument)", ps->_function->_fname.UTF8String ?: "?");
    }
    return v;
}

// The pipeline a dispatch of threadgroup size l runs: ps, or for a size the road does not run (over the device's
// per-dimension limit, which the SPIR-V road linearizes) or once a GPU fault turned the road off in the process
// (nvmtl_air_nir_gpu_fault), the kernel's SPIR-V twin, made once
NVMTLComputePipelineState *nvmtl_air_nir_for_size(NVMTLComputePipelineState *ps, const uint32_t l[3])
{
    if (!ps || ps->_road != 1) return ps;
    const BOOL fallen = atomic_load_explicit(&g_air_nir_fallen, memory_order_acquire);
    if (!fallen && nvmtl_vk_air_nir_size_ok(&ps->_p, l)) return ps;
    id twin;
    @synchronized (ps) {
        twin = ps->_spvTwin;
        if (!twin) { @autoreleasepool {
            NVMTLFunction *f = ps->_function;
            NVMTLComputePipelineState *t = nil; NSString *why = nil;
            if (ps->_nirTg.count) {
                NSData *spirv = nvmtl_translate_variant(f, nil, ps->_nirTg, &why);
                t = spirv ? [NVMTLComputePipelineState new] : nil;
                if (t && nvmtl_vk_compute_pipeline_create(spirv.bytes, spirv.length, &t->_p)) t = nil;
                if (t) t->_function = f;
            } else {
                NSError *e = nil;
                g_air_nir_force_spirv = 1;
                t = (NVMTLComputePipelineState *)[(id<MTLDevice>)gNVMTLMainDevice newComputePipelineStateWithFunction:f error:&e];
                g_air_nir_force_spirv = 0;
                if (![t isKindOfClass:[NVMTLComputePipelineState class]]) t = nil;
            }
            if (fallen)
                nvmtl_air_nir_line("air-nir: kernel %s dispatched after a GPU fault turned the road off: %s", f->_fname.UTF8String ?: "?",
                                   t ? "its SPIR-V twin runs it" : "no SPIR-V twin, the road's pipeline runs it");
            else
                nvmtl_air_nir_line("air-nir: kernel %s dispatched with threadgroup %ux%ux%u, which the road does not run: %s",
                                   f->_fname.UTF8String ?: "?", l[0], l[1], l[2], t ? "its SPIR-V twin runs it" : "no SPIR-V twin either");
            twin = ps->_spvTwin = t ?: (id)[NSNull null];
        } }
    }
    return twin == (id)[NSNull null] ? ps : (NVMTLComputePipelineState *)twin;
}

// The align guard's build of a kernel on the road (nvmtl_align_guard_pick): translated again with no buffer access
// promising more than 4 bytes, at the same size and lengths. 0 on success.
int nvmtl_air_nir_safe_build(const nvk_pipeline *base, nvk_pipeline *out)
{ @autoreleasepool {
    NSArray *o = (__bridge NSArray *)base->nir_owner;
    if (![o isKindOfClass:[NSArray class]] || o.count != 3) return -1;
    NVMTLFunction *f = o[0]; NSDictionary *tg = [o[1] count] ? o[1] : nil, *sw = [o[2] count] ? o[2] : nil;
    struct nvmtl_air_nir_result res; void *nir = NULL; NSString *path = nil, *memoKey = nil, *why = nil; BOOL hit = NO;
    if (nvmtl_air_nir_shader(f, tg, NVMTL_AIR_NIR_ALIGN4, base->nir_local, nil, nil, sw, &res, &nir, &why, &path, &memoKey, &hit, NULL)) {
        nvmtl_air_nir_line("air-nir: kernel %s: no build without alignment promises: %s", f->_fname.UTF8String ?: "?", why.UTF8String ?: "?");
        return -1;
    }
    if (nvmtl_vk_compute_pipeline_create_nir(nir, &res, base->nir_local, out)) { pnvk_air_nir_free(nir); return -1; }
    out->ag_mask = 0; out->kept8[0] = base->kept8[0];
    out->nir_owner = (void *)CFBridgingRetain(o);
    return 0;
} }

// ---- render pipelines (phase 3) -----------------------------------------------------------------------------------
//
// newRenderPipelineStateWithDescriptor: asks here first: both stages through the frontend, the pipeline from their NIR
// with the SPIR-V road's layout and state (nvmtl_vk_pipeline_create_nir). When either stage is refused, when the pipeline
// needs one of the SPIR-V road's rewrites of render stages, or when NVK will not make it, the whole pipeline takes the
// SPIR-V road exactly as before, and the reason is logged once per pipeline. The varyings take the Locations the
// translator's reflection gives them, the fragment's moved onto the vertex outputs of the same name by the link the SPIR-V
// road applies to its module (nvmtl_varying_remap), so both roads link a pipeline the same way.

static _Atomic unsigned long long g_air_nir_rroads[2], g_air_nir_rfallbacks;

void nvmtl_air_nir_render_note(NVMTLFunction *vf, NVMTLFunction *ff, BOOL road, NSString *why, uint64_t ns)
{
    atomic_fetch_add(&g_air_nir_rroads[road ? 1 : 0], 1);
    if (why) atomic_fetch_add(&g_air_nir_rfallbacks, 1);
    if (vf && (road || why)) {
        static NSMutableSet *said; static os_unfair_lock lock = OS_UNFAIR_LOCK_INIT;
        NSString *key = [NSString stringWithFormat:@"%@/%@%d", vf->_fname ?: @"?", ff ? ff->_fname ?: @"?" : @"-", road ? 1 : 0];
        os_unfair_lock_lock(&lock);
        if (!said) said = [NSMutableSet new];
        const BOOL first = said.count < 1024 && ![said containsObject:key];
        if (first) [said addObject:key];
        os_unfair_lock_unlock(&lock);
        if (first && road)
            nvmtl_air_nir_line("air-nir: pipeline %s / %s: AIR to NIR (%.2f ms, %s)", vf->_fname.UTF8String ?: "?",
                               ff ? ff->_fname.UTF8String ?: "?" : "-", (double)ns / 1e6,
                               g_air_nir_hit ? "both stages' NIR from the shader cache" : "translated");
        else if (first)
            nvmtl_air_nir_line("air-nir: pipeline %s / %s stays on the SPIR-V road: %s", vf->_fname.UTF8String ?: "?",
                               ff ? ff->_fname.UTF8String ?: "?" : "-", why.UTF8String ?: "?");
    }
    // round 14: the function a stage's refusal names ("vertex f: ...", "fragment f: ..."), or the pipeline's two
    if (vf && !road && why) {
        NSString *vp = [NSString stringWithFormat:@"vertex %@: ", vf->_fname ?: @"?"];
        NSString *fp = ff ? [NSString stringWithFormat:@"fragment %@: ", ff->_fname ?: @"?"] : nil;
        if ([why hasPrefix:vp]) nvmtl_air_nir_spirv_notice("vertex", vf->_fname, [why substringFromIndex:vp.length]);
        else if (fp && [why hasPrefix:fp]) nvmtl_air_nir_spirv_notice("fragment", ff->_fname, [why substringFromIndex:fp.length]);
        else nvmtl_air_nir_spirv_notice("pipeline", [NSString stringWithFormat:@"%@ / %@", vf->_fname ?: @"?", ff ? ff->_fname ?: @"?" : @"-"], why);
    }
    const unsigned long long n = atomic_load(&g_air_nir_rroads[0]) + atomic_load(&g_air_nir_rroads[1]);
    if (n && !(n & (n - 1)))
        nvlog_notice("render roads in %s: AIR to NIR %llu pipeline(s), SPIR-V %llu pipeline(s); %llu took the SPIR-V road "
                     "after AIR to NIR said no", getprogname() ?: "?", atomic_load(&g_air_nir_rroads[1]),
                     atomic_load(&g_air_nir_rroads[0]), atomic_load(&g_air_nir_rfallbacks));
}

// The pipeline a render encoder binds for ps: ps, or once a GPU fault turned the road off in the process, a road
// pipeline's SPIR-V twin, made at its first bind from the descriptor it was made with (the road is off by then, so
// that is the SPIR-V road). Pipelines already in command buffers keep theirs.
int nvmtl_air_nir_fallen(void) { return atomic_load_explicit(&g_air_nir_fallen, memory_order_relaxed); }

NVMTLRenderPipelineState *nvmtl_air_nir_render_bound(NVMTLRenderPipelineState *ps)
{
    if (!ps || ps->_road != 1 || !atomic_load_explicit(&g_air_nir_fallen, memory_order_acquire)) return ps;
    id twin;
    @synchronized (ps) {
        twin = ps->_spvTwin;
        if (!twin) { @autoreleasepool {
            MTLRenderPipelineDescriptor *d = [ps->_descriptor isKindOfClass:[MTLRenderPipelineDescriptor class]] ? ps->_descriptor : nil;
            NSError *e = nil;
            id t = d ? [(id<MTLDevice>)gNVMTLMainDevice newRenderPipelineStateWithDescriptor:d error:&e] : nil;
            if (![t isKindOfClass:[NVMTLRenderPipelineState class]] || ((NVMTLRenderPipelineState *)t)->_road) t = nil;
            nvmtl_air_nir_line("air-nir: pipeline %s / %s bound after a GPU fault turned the road off: %s", ps->_vname.UTF8String ?: "?",
                               ps->_fname.UTF8String ?: "?", t ? "its SPIR-V twin draws" : "no SPIR-V twin, the road's pipeline draws");
            twin = ps->_spvTwin = t ?: (id)[NSNull null];
        } }
    }
    return twin == (id)[NSNull null] ? ps : (NVMTLRenderPipelineState *)twin;
}

// A GPU fault in this process (nvmtl_vk.c: a channel rebuild dropped a submission, or the device was lost). When the
// road was on and made any pipeline, it is turned off for the rest of the process: new pipelines and variants take the
// SPIR-V road, the road's pipelines switch to their SPIR-V twins at their next bind or dispatch
// (nvmtl_air_nir_render_bound, nvmtl_air_nir_for_size), and the process name goes on this build's fallback list so its
// next launches start on the SPIR-V road. Said once in the system log. NVMTL_AIR_NIR=0 keeps the road off everywhere.
void nvmtl_air_nir_gpu_fault(const char *what)
{
    if (!g_air_nir_started) return;
    const unsigned long long made = atomic_load(&g_air_nir_roads[1]) + atomic_load(&g_air_nir_variants[1]) + atomic_load(&g_air_nir_rroads[1]);
    if (!made || atomic_exchange(&g_air_nir_fallen, 1)) return;
    const char *me = getprogname() ?: "?";
    nvlog_notice("AIR to NIR off in %s from now on: a GPU fault (%s) after %llu pipeline(s) and variant(s) on the road; new "
                 "pipelines take the SPIR-V road, the road's switch to their SPIR-V twins at their next use, and %s %s",
                 me, what ? what : "?", made, g_air_nir_off_path[0] ? "its next launches start on the SPIR-V road with this driver build:" :
                 "its next launches are not told (no shader-cache folder)", g_air_nir_off_path[0] ? g_air_nir_off_path : "");
    char line[256];
    if (!g_air_nir_off_path[0] || !nvmtl_air_nir_off_line(line, sizeof line, me)) return;
    // written here, not on the cache queue: a process whose device is lost may be about to end
    const int fd = open(g_air_nir_off_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    const size_t n = strlen(line);
    if (fd < 0 || write(fd, line, n) != (ssize_t)n) nvlog("air-nir: the fallback list %s was not written (%s)", g_air_nir_off_path, strerror(errno));
    if (fd >= 0) close(fd);
}

// Whether newRenderPipelineState asks the road for the pipeline of vf and ff; NO with *why left nil when the road is off
// for the process. Every pipeline whose stages the SPIR-V road rewrites goes that road.
BOOL nvmtl_air_nir_render_wanted(NVMTLFunction *vf, NVMTLFunction *ff, BOOL noFrag, uint32_t a8mask, BOOL amplified,
                                 id samplePayload, BOOL tess, NSString **why)
{
    if (!vf || !nvmtl_air_nir_on()) return NO;
    // round 14: a pipeline with no fragment function takes the road, its vertex stage the frontend's and the SPIR-V
    // road's empty fragment module standing in for the fragment stage, as on that road (nvmtl_air_nir_render_pipeline)
    if (!ff || (noFrag && ff != nvmtl_empty_fragment())) { *why = @"it has no fragment function"; return NO; }
    if (!vf->_air.length || (!noFrag && !ff->_air.length)) { *why = @"a stage has no AIR (a variant made from SPIR-V)"; return NO; }
    if (vf->_spirvOnly || (!noFrag && ff->_spirvOnly)) { *why = @"a stage's AIR is the translator's rewrite (a stage-in layout)"; return NO; }
    if (getenv("NVMTL_BDA_PROBE_FILE")) { *why = @"a replacement module may be configured (NVMTL_BDA_PROBE_FILE)"; return NO; }
    if (a8mask && !g_air_nir_v11) { *why = @"it renders to an A8 target (its fragment stage is the translator's A8 variant) and this NVK's frontend is older than version 11"; return NO; }
    if (amplified) { *why = @"vertex amplification (its stages are the translator's multiview variants)"; return NO; }
    // A stage newFunctionWithName: made without the translator (phase 4) has no SPIR-V to read: the frontend translated it,
    // and it refuses [[stencil]] outputs, and [[color(n)]] inputs unless it was asked for them (nvmtl_air_nir_fetch_ok), so
    // neither applies. A post-tessellation vertex function (tess: the caller read it from the reflection, as the SPIR-V
    // road's module says it) takes the road with an NVK of version 8: its evaluation stage the frontend's, the control
    // and vertex stages the SPIR-V road's (nvmtl_vk_pipeline_create_nir).
    if (tess && !g_air_nir_v8) { *why = @"tessellation (this NVK's frontend is older than version 8)"; return NO; }
    // round 13 (version 11): a GL program takes the road, its uniform-buffer variant the road's too (nvmtl_air_nir_gl_variant)
    if (!g_air_nir_v11 && (nvmtl_gl_uniform_index(vf) < 32 || (!noFrag && nvmtl_gl_uniform_index(ff) < 32))) { *why = @"the GL uniform buffer (this NVK's frontend is older than version 11)"; return NO; }
    if (!ff->_spirvLazy && nvmtl_spirv_fetch_mask(ff->_spirv.bytes, ff->_spirv.length) && !nvmtl_air_nir_fetch_ok()) {
        *why = g_air_nir_v6 ? @"it reads [[color(n)]] as a sampled image here (framebuffer fetch off: copies or a direct read) and this NVK's frontend is older than version 13"
                            : @"it reads [[color(n)]] (framebuffer fetch) and this NVK's frontend is older than version 6"; return NO; }
    if (!g_air_nir_v11 && !ff->_spirvLazy && nvmtl_spirv_stencil_emu(ff->_spirv.bytes, ff->_spirv.length)) { *why = @"it exports stencil (emulated on the SPIR-V road) and this NVK's frontend is older than version 11"; return NO; }
    // round 19 (version 13): the frontend reads programmable sample positions as the translator does (the push range at 96)
    if (samplePayload && samplePayload != [NSNull null] && !g_air_nir_v13) { *why = @"it reads programmable sample positions and this NVK's frontend is older than version 13"; return NO; }
    if (g_app_profile) {
        NVMTLFunction *fs[2] = { vf, ff };
        for (int i = 0; i < 2; i++) {
            NSData *sp = nvmtl_function_spirv(fs[i], "the application profile reads it");
            size_t en = 0; uint32_t *edited = sp.length ? nvmtl_app_profile_edit_module(g_app_profile, sp.bytes, sp.length, &en) : NULL;
            if (edited) { free(edited); *why = @"the application profile edits a stage's SPIR-V"; return NO; }
        }
    }
    return YES;
}

// A stage's varyings as the translator's reflection gives them, user semantic (or field name) to Location, a
// fragment's moved by the link; nil (and *why) when they cannot be handed over
static NSDictionary *nvmtl_air_nir_varyings(NVMTLFunction *f, const uint32_t *remap, NSString **why)
{
    NSDictionary *r = nvmtl_function_reflection(f);
    NSArray *vs = [r isKindOfClass:[NSDictionary class]] ? r[@"varyings"] : nil;
    if (![vs isKindOfClass:[NSArray class]]) { *why = [NSString stringWithFormat:@"%@ has no reflected varyings", f->_fname]; return nil; }
    NSMutableDictionary *d = [NSMutableDictionary new];
    for (id v in vs) {
        NSNumber *l = [v isKindOfClass:[NSDictionary class]] ? ((NSDictionary *)v)[@"location"] : nil;
        NSString *k = nvmtl_varying_key(v);
        if (!k || ![l isKindOfClass:[NSNumber class]] || l.unsignedIntValue >= 128 || !nvmtl_varying_one_location(v)) {
            *why = [NSString stringWithFormat:@"a varying of %@ is not one named Location", f->_fname]; return nil; }
        const uint32_t L = remap ? remap[l.unsignedIntValue] : l.unsignedIntValue;
        if (L >= 32 || d[k]) { *why = [NSString stringWithFormat:@"a varying of %@ is past Location 31 or named twice", f->_fname]; return nil; }
        d[k] = @(L);
    }
    return d;
}

// Whether attachment 0 blends with a second source (VK_BLEND_FACTOR_SRC1_*: 15 to 18), as newRenderPipelineState found
static BOOL nvmtl_air_nir_dual_blend(const nvk_rt *rt)
{
    const nvk_blend_state *b = rt->ncol ? &rt->blend[0] : NULL;
    BOOL (^src1)(uint32_t) = ^BOOL(uint32_t f) { return f >= 15 && f <= 18; };
    return b && b->enabled && (src1(b->src_rgb) || src1(b->dst_rgb) || src1(b->src_alpha) || src1(b->dst_alpha));
}

// Round 13: a GL program's uniform-buffer variant on the road, as the SPIR-V road makes its own of the translator's modules
// (nvmtl_vk_pipeline_try_gl_uniform after a pipeline that has a GL uniform buffer, not a tessellation one): each stage with
// a GL uniform buffer made again with NVMTL_AIR_NIR_GL_UNIFORM (its reads of that buffer from binding 641, its key with
// the slot), the other stage the base's, the variant base's gl_uniform_alt; the draw takes it when the bound buffer holds
// the bytes it reads (nvmtl_uniform_cbuf_pick), as on the SPIR-V road. A stage the frontend will not so make keeps its
// table reads (the base's stage); no stage made so, no variant, as when the translator's promotion declines.
static void nvmtl_air_nir_gl_variant(NVMTLFunction *vf, NVMTLFunction *ff, NSDictionary *vv, NSDictionary *fv,
                                     NSDictionary *vkey, NSDictionary *fkey, void *vn, const struct nvmtl_air_nir_result *vres,
                                     void *fn, const struct nvmtl_air_nir_result *fres, const nvk_rt *rt,
                                     const nvk_vertex_input *vin, uint32_t samples, nvk_pipeline *base)
{
    const uint32_t gi[2] = { nvmtl_gl_uniform_index(vf), nvmtl_gl_uniform_index(ff) };
    if ((gi[0] >= 32 && gi[1] >= 32) || !nvmtl_vk_gl_uniform_nir_on()) return;
    NVMTLFunction *fs[2] = { vf, ff }; NSDictionary *vary[2] = { vv, fv }, *keys[2] = { vkey, fkey };
    void *nir[2] = { vn, fn }, *made[2] = { NULL, NULL };
    struct nvmtl_air_nir_result res[2] = { *vres, *fres };
    uint32_t slot[2] = { 0, 0 }, extent[2] = { 0, 0 };
    const uint32_t one[3] = { 1, 1, 1 };
    for (int s = 0; s < 2; s++) {
        if (gi[s] >= 32) continue;
        NSMutableDictionary *k = [keys[s] mutableCopy]; k[@"gl_uniform"] = @(gi[s]);
        NSString *why = nil, *path = nil, *memoKey = nil; BOOL hit = NO; uint32_t k8 = 0;
        struct nvmtl_air_nir_result r;
        if (nvmtl_air_nir_shader(fs[s], nil, NVMTL_AIR_NIR_ALIGN4 | NVMTL_AIR_NIR_GL_UNIFORM, one, vary[s], k, fs[s]->_samplerStates,
                                 &r, &made[s], &why, &path, &memoKey, &hit, &k8) || !made[s]) {
            nvlog("uniform-cbuf: %s slot %u stays physical on the AIR-to-NIR road: %s", s ? "fragment" : "vertex", gi[s], why.UTF8String ?: "?");
            made[s] = NULL; continue;
        }
        if (k8 != base->kept8[s] || !r.gl_uniform_extent) { pnvk_air_nir_free(made[s]); made[s] = NULL; continue; }
        res[s] = r; nir[s] = made[s]; slot[s] = gi[s] + 1; extent[s] = r.gl_uniform_extent;
    }
    nvmtl_vk_pipeline_gl_uniform_nir(nir[0], &res[0], nir[1], &res[1], slot, extent, rt, vin, samples, base);
    if (base->gl_uniform_alt) {
        nvk_pipeline *alt = (nvk_pipeline *)base->gl_uniform_alt;
        alt->kept8[0] = base->kept8[0]; alt->kept8[1] = base->kept8[1];
    }
    for (int s = 0; s < 2; s++) if (made[s]) pnvk_air_nir_free(made[s]);
}

// The pipeline of vf and ff from their NIR into *out, or -1 and why not. Render stages promise no buffer alignment
// above 4 bytes (NVMTL_AIR_NIR_ALIGN4), as the SPIR-V road builds every render module whose accesses promise more SAFE.
int nvmtl_air_nir_render_pipeline(NVMTLFunction *vf, NVMTLFunction *ff, const nvk_rt *rt, const nvk_vertex_input *vin,
                                  uint32_t samples, NSString *vdesc, const nvk_tess_desc *td, nvk_pipeline *out, NSString **why)
{
    // round 13: made behind the pipeline's crash marker (nvmtl_compile_mark), removed on every way out; a pipeline whose
    // marker, or one of whose functions' (their reflection at newFunctionWithName:), a dead process left takes the
    // SPIR-V road
    char cid[33], cfid[2][33], cwho[256];
    __attribute__((cleanup(nvmtl_compile_unmark_at))) char cmark[PATH_MAX];
    cmark[0] = 0;
    nvmtl_compile_id(vf, ff, cid); nvmtl_compile_id(vf, nil, cfid[0]); nvmtl_compile_id(ff, nil, cfid[1]);
    NSString *cwhat = [NSString stringWithFormat:@"pipeline %@+%@", vf->_fname ?: @"?", ff->_fname ?: @"?"];
    const char *cids[3] = { cid, cfid[0], cfid[1] };
    for (int i = 0; i < 3; i++) {
        if (!nvmtl_compile_left(cids[i], "nir", cwho, sizeof cwho)) continue;
        nvmtl_compile_said(cids[i], "nir", i ? [NSString stringWithFormat:@"function %@", i == 1 ? vf->_fname : ff->_fname].UTF8String : cwhat.UTF8String,
                           cwho, "its render pipelines take the SPIR-V road");
        *why = @"a process died while it made this pipeline or one of its functions on the road (its crash marker was left): the SPIR-V road";
        return -1;
    }
    nvmtl_compile_mark(cid, "nir", cwhat.UTF8String, cmark);
    // a post-tessellation stage's spacing and vertex order: the execution modes the SPIR-V road sets on its module
    // (nvmtl_vk_pipeline_create_impl_lifetime_body), NVMTL_TESS_ORDER_FLIP included
    NSMutableDictionary *vkey = [@{ @"stage": @"vertex", @"vertex_descriptor": vdesc ?: @"" } mutableCopy];
    if (td) {
        const char *flip = getenv("NVMTL_TESS_ORDER_FLIP"); const int fl = flip && *flip == '1';
        vkey[@"tess"] = @[ @(td->partition == 2 ? 3u : td->partition == 3 ? 2u : 1u), @(((td->winding == 0) != fl) ? 5u : 4u) ];
    }
    // round 19 (version 13): an amplified pipeline (its view mask the views of its count): both stages read the view index
    const uint32_t amp = rt->view_mask ? (uint32_t)__builtin_popcount(rt->view_mask) : 0;
    if (amp > 1) vkey[@"amp"] = @(amp);
    // round 14: no fragment function: the SPIR-V road's empty fragment module stands in (nvmtl_vk_pipeline_create_nir)
    const BOOL noFrag = ff == nvmtl_empty_fragment();
    uint32_t remap[128]; uint8_t have[128];
    const int link = noFrag ? 0 : nvmtl_varying_remap(vf, ff, remap, have, NULL);
    NSDictionary *vv = nvmtl_air_nir_varyings(vf, NULL, why), *fv = !vv ? nil : noFrag ? @{} : nvmtl_air_nir_varyings(ff, link > 0 ? remap : NULL, why);
    if (!vv || !fv) return -1;
    const uint32_t one[3] = { 1, 1, 1 };
    struct nvmtl_air_nir_result vres, fres; void *vn = NULL, *fn = NULL; NSString *path = nil, *memoKey = nil; BOOL vhit = NO, fhit = NO;
    NSString *stageWhy = nil; uint32_t vk8 = 0, fk8 = 0;
    if (nvmtl_air_nir_shader(vf, nil, NVMTL_AIR_NIR_ALIGN4, one, vv, vkey,
                             vf->_samplerStates, &vres, &vn, &stageWhy, &path, &memoKey, &vhit, &vk8)) {
        *why = [NSString stringWithFormat:@"vertex %@: %@", vf->_fname, stageWhy ?: @"?"]; return -1; }
    // round 13: a pipeline with A8Unorm attachments, its fragment stage storing alpha in their red lanes (version 11)
    NSMutableDictionary *fkey = [(rt->a8_mask ? @{ @"stage": @"fragment", @"a8": @(rt->a8_mask) } : @{ @"stage": @"fragment" }) mutableCopy];
    if (amp > 1) fkey[@"amp"] = @(amp);
    if (noFrag) { memset(&fres, 0, sizeof fres); fres.size = sizeof fres; fres.stage = NVMTL_AIR_NIR_STAGE_FRAGMENT; fhit = YES; }
    else if (nvmtl_air_nir_shader(ff, nil, NVMTL_AIR_NIR_ALIGN4, one, fv, fkey,
                             ff->_samplerStates, &fres, &fn, &stageWhy, &path, &memoKey, &fhit, &fk8)) {
        pnvk_air_nir_free(vn);
        *why = [NSString stringWithFormat:@"fragment %@: %@", ff->_fname, stageWhy ?: @"?"]; return -1; }
    int rc = -1;
    if (vres.stage != NVMTL_AIR_NIR_STAGE_VERTEX || fres.stage != NVMTL_AIR_NIR_STAGE_FRAGMENT)
        *why = @"a stage is not the function the descriptor names it as";
    else if ((td != NULL) != (vres.tess_domain != 0) || (td && (vres.tess_domain != td->patch_type || vres.tess_control_points != td->n)))
        *why = @"the vertex stage's tessellation is not the pipeline's";
    else if (nvmtl_air_nir_dual_blend(rt) && !(fres.fragment_flags & NVMTL_AIR_NIR_FS_DUAL_SOURCE))
        *why = [NSString stringWithFormat:@"%@ uses a dual-source blend factor and writes no [[color(0), index(1)]]", ff->_fname];
    else {
        rc = 0;
        NVMTLFunction *fs[2] = { vf, ff }; const struct nvmtl_air_nir_result *rs[2] = { &vres, &fres };
        for (int i = 0; i < 2 && !rc; i++) {
            if (!rs[i]->static_sampler_count) continue;
            uint32_t slots[32]; unsigned n = 0;
            (void)nvmtl_air_nir_statics_compare(fs[i], rs[i]);
            if (nvmtl_air_nir_reflected_statics(fs[i], slots, &n) || !nvmtl_air_nir_statics_match(rs[i], slots, n)) {
                *why = [NSString stringWithFormat:@"the constexpr samplers of %@ would not sit at the slots the translator's reflection binds", fs[i]->_fname];
                rc = -1;
            }
        }
        if (!rc) nvmtl_air_nir_ws_arm();
        if (!rc && nvmtl_vk_pipeline_create_nir(vn, &vres, fn, &fres, rt, vin, samples, td, out)) {
            *why = @"NVK would not make a pipeline of the two stages' NIR"; rc = -1; }
        if (!rc) { out->kept8[0] = vk8; out->kept8[1] = fk8; }
        if (!rc && !td && !noFrag) nvmtl_air_nir_gl_variant(vf, ff, vv, fv, vkey, fkey, vn, &vres, fn, &fres, rt, vin, samples, out);
    }
    pnvk_air_nir_free(vn); if (fn) pnvk_air_nir_free(fn);
    g_air_nir_hit = vhit && fhit;
    return rc;
}

// ---- phase 4: functions made without the translator --------------------------------------------------------------
//
// newFunctionWithName: (and its function-constant variants) ask the frontend first (nvmtl_air_nir_lazy): a kernel, vertex
// or fragment function it translates, and whose reflection it gives in the translator's form (nvk/air: the bindings,
// varyings, vertex attributes and default threadgroup size the plugin reads), is made with that reflection and no SPIR-V.
// The translator runs the first time something needs SPIR-V of it (nvmtl_function_spirv: a pipeline or variant the road
// does not make, a rewrite of the SPIR-V road's, a pipeline NVK refuses), and then exactly as newFunctionWithName: would
// have run it. A function the frontend refuses or does not reflect is made as before. NVMTL_AIR_NIR=0, a process the
// fallback list names, an application profile and the check run (NVMTL_AIR_NIR_REFL_CHECK=1, development builds) make
// every function as before.

static _Atomic unsigned long long g_lazy_made, g_lazy_spirv, g_lazy_ns, g_lazy_spirv_ns;

// What the check run compares (development builds): NVMTL_AIR_NIR_REFL_CHECK=1 makes every function as before and
// compares the frontend's reflection of it with the translator's, key by key
static int nvmtl_air_nir_refl_check_on(void)
{
#if NVMTL_RELEASE
    return 0;
#else
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_AIR_NIR_REFL_CHECK"); on = e && e[0] == '1'; }
    return on;
#endif
}

static void nvmtl_air_nir_lazy_report(void)
{
    const unsigned long long n = atomic_load(&g_lazy_made), k = atomic_load(&g_lazy_spirv);
    if (!n) return;
    nvlog_notice("functions in %s: %llu made without the translator (%.1f ms of the frontend), %llu of them translated later "
                 "(%.1f ms of the translator)", getprogname() ?: "?", n, (double)atomic_load(&g_lazy_ns) / 1e6, k,
                 (double)atomic_load(&g_lazy_spirv_ns) / 1e6);
}

// A pixel-coordinate MTLSamplerDescriptor's state (NVMTLSamplerState _pixelState: the translator's names) as the AIR
// constexpr-sampler words the frontend reads (reflect::StaticSamplerState::from_air_words, the other way); NO for a
// state the words cannot hold (MirrorClampToEdge)
static BOOL nvmtl_air_nir_sampler_words(NSDictionary *st, uint64_t w[2])
{
    if (![st isKindOfClass:[NSDictionary class]]) return NO;
    NSUInteger (^pick)(NSString *, NSArray *) = ^NSUInteger(NSString *key, NSArray *names) {
        id v = st[key]; NSUInteger i = [v isKindOfClass:[NSString class]] ? [names indexOfObject:v] : NSNotFound; return i; };
    const NSUInteger border = pick(@"border_color", @[ @"TransparentBlack", @"OpaqueBlack", @"OpaqueWhite" ]);
    const NSUInteger fmin = pick(@"min_filter", @[ @"Nearest", @"Linear", @"Bicubic" ]), fmag = pick(@"mag_filter", @[ @"Nearest", @"Linear", @"Bicubic" ]);
    const NSUInteger mip = pick(@"mip_filter", @[ @"None", @"Nearest", @"Linear" ]);
    const NSUInteger cmp = pick(@"compare_function", @[ @"None", @"Less", @"LessEqual", @"Greater", @"GreaterEqual", @"Equal", @"NotEqual", @"Always", @"Never" ]);
    const NSUInteger red = pick(@"reduction", @[ @"WeightedAverage", @"Minimum", @"Maximum" ]);
    if (border == NSNotFound || fmin == NSNotFound || fmag == NSNotFound || mip == NSNotFound || cmp == NSNotFound || red == NSNotFound) return NO;
    uint64_t a = 0;
    NSString *const keys[3] = { @"address_mode_s", @"address_mode_t", @"address_mode_r" };
    for (int k = 0; k < 3; k++) {
        const NSUInteger m = pick(keys[k], @[ @"ClampToZero", @"ClampToEdge", @"Repeat", @"MirroredRepeat", @"ClampToBorder" ]);
        if (m == NSNotFound) return NO;
        a |= (uint64_t)(m == 4 ? 0 : m) << (3 * k);   // ClampToBorder is code 0 with a border colour (that is not transparent black)
    }
    float (^num)(NSString *, float) = ^float(NSString *key, float d) { id v = st[key]; return [v isKindOfClass:[NSNumber class]] ? [v floatValue] : d; };
    uint16_t (^half)(float) = ^uint16_t(float x) {
        if (!(x == x)) x = 0;
        if (x > 65504.0f) x = 65504.0f;
        if (x < -65504.0f) x = -65504.0f;
        _Float16 h = (_Float16)x; uint16_t b; memcpy(&b, &h, sizeof b); return b; };
    const float an = num(@"max_anisotropy", 1);
    const uint64_t aniso = an >= 1 && an <= 16 ? (uint64_t)an - 1 : 0;
    w[0] = a | ((uint64_t)fmag << 9) | ((uint64_t)fmin << 11) | ((uint64_t)mip << 13) |
           ((uint64_t)([st[@"coordinates"] isEqual:@"Pixel"] ? 1 : 0) << 15) | ((uint64_t)cmp << 16) | (aniso << 20) |
           ((uint64_t)half(num(@"lod_min_clamp", 0)) << 24) | ((uint64_t)half(num(@"lod_max_clamp", 65504.0f)) << 40) |
           ((uint64_t)border << 56) | ((uint64_t)red << 58);
    w[1] = half(num(@"lod_bias", 0));
    return YES;
}

// Every bound pixel-coordinate sampler as words, slot to [word0, word1]; nil and *why when one cannot be carried
static NSDictionary *nvmtl_air_nir_sampler_words_all(NSDictionary *states, NSString **why)
{
    NSMutableDictionary *out = [NSMutableDictionary dictionaryWithCapacity:states.count];
    for (NSString *k in states) {
        uint64_t w[2];
        if (!nvmtl_air_nir_sampler_words(states[k], w)) {
            if (why) *why = [NSString stringWithFormat:@"the pixel-coordinate sampler at slot %@ has a state the AIR words do not hold", k];
            return nil;
        }
        out[[NSString stringWithFormat:@"%ld", (long)k.integerValue]] = @[ @(w[0]), @(w[1]) ];
    }
    return out;
}

// The frontend's reflection of f, as newFunctionWithName: asks for it: the function translated with NVMTL_AIR_NIR_REFLECT
// as its pipeline asks (a kernel at the size its reflection gives, 64x1x1, with the flags and the threadgroup-memory
// lengths of nvmtl_air_nir_make, its NIR stored where the pipeline looks it up; a vertex or fragment function with its own
// Locations), the reflection kept in the shader cache ("nrf1": the AIR, the entry, the constants, the stage, this NVK and
// LLVM). nil and *why when the frontend refuses the function, or translates it but does not reflect it.
static NSDictionary *nvmtl_air_nir_function_reflection(NVMTLFunction *f, NSString **why)
{
    NVMTLAirDigest *ad = nvmtl_air_state(f->_air);
    const BOOL kernel = [f->_stage isEqualToString:@"kernel"];
    // a kernel as nvmtl_air_nir_make asks; a render stage with the device's robustness and no buffer alignment above 4,
    // as nvmtl_air_nir_render_pipeline asks, but with its own Locations (the pipeline hands it the linked ones)
    const uint32_t flags = kernel ? nvmtl_air_nir_flags(0, NO) : (nvmtl_air_nir_flags(NVMTL_AIR_NIR_ALIGN4, YES) & ~NVMTL_AIR_NIR_VARYINGS);
    NSDictionary *k = @{ @"abi": @8, @"entry": f->_fname ?: @"", @"constants": f->_fc ?: @{}, @"stage": f->_stage ?: @"",
                         @"ids": g_air_nir_ids ?: @"", @"flags": @(flags) };
    NSData *tail = [NSJSONSerialization dataWithJSONObject:k options:NSJSONWritingSortedKeys error:NULL];
    NSString *path = ad && tail ? nvmtl_roadcache_path_air(ad, tail, @"nrf1") : nil;   // round 30: the road's own tag
    NSString *memoKey = path ?: (ad && tail ? nvmtl_roadcache_memo_key_air(ad, tail, @"nrf1") : nil);
    const BOOL warm = f->_fc.count && !g_nirwarm_job;   // round 13: the warm-up of a function made with constants
    if (warm) nvmtl_nirwarm_kick(f, path);
    NSData *e = memoKey ? [nvmtl_memo() objectForKey:memoKey] : nil;
    if (!e) e = nvmtl_cache_read(path);
    if (!e && warm && path && nvmtl_fcwarm_take_or_join(path)) {
        e = memoKey ? [nvmtl_memo() objectForKey:memoKey] : nil;
        if (!e) e = nvmtl_cache_read(path);
    }
    if (e.length >= 1 && warm && path) nvmtl_nirwarm_note_hit(path, f, "nrf1");
    if (e.length >= 1) {
        const char tag = ((const char *)e.bytes)[0];
        NSData *body = [e subdataWithRange:NSMakeRange(1, e.length - 1)];
        if (tag == 'R') {
            NSDictionary *d = [NSJSONSerialization JSONObjectWithData:body options:0 error:NULL];
            if ([d isKindOfClass:[NSDictionary class]] && d.count) {
                if (memoKey) [nvmtl_memo() setObject:e forKey:memoKey cost:e.length];
                nvmtl_cache_touch(path);
                return d;
            }
        } else if (tag == 'N') {
            if (memoKey) [nvmtl_memo() setObject:e forKey:memoKey cost:e.length];
            *why = [[NSString alloc] initWithData:body encoding:NSUTF8StringEncoding] ?: @"refused before";
            return nil;
        }
    }
    uint32_t local[3] = { 1, 1, 1 };
    if (kernel) { local[0] = 64; }
    struct nvmtl_air_nir_result res;
    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW);
    // round 13: for its reflection only (NVMTL_AIR_NIR_REFLECT_ONLY, not in the keys): a kernel's [[stage_in]] members, whose
    // layout only a pipeline gives, read 0 and the result is not kept as the kernel's NIR (NVMTL_AIR_NIR_RES_NO_PIPELINE)
    int st = nvmtl_air_nir_translate(f, nil, flags | NVMTL_AIR_NIR_REFLECT | (g_air_nir_v11 ? NVMTL_AIR_NIR_REFLECT_ONLY : 0),
                                     local, nil, nil, NULL, NULL, 0, 0, &res);
    // round 30 (version 16): a pointer into a buffer the frontend keeps, used as a value, is an address: reflected as its
    // stage is then made, every buffer read at its address by Metal's contract (NVMTL_AIR_NIR_NO_ORACLE; the reflection does
    // not depend on which buffers are kept); the translator is not asked. Its NIR is not kept as the kernel's.
    BOOL addresses = NO;
    if (st == NVMTL_AIR_NIR_UNSUPPORTED && g_air_nir_v16 && g_air_nir_v15 &&
        (res.resource_flags & NVMTL_AIR_NIR_RES_ADDRESSES)) {
        if (res.nir) pnvk_air_nir_free(res.nir);
        free(res.reflection); free(res.no_oracle);
        addresses = YES;
        st = nvmtl_air_nir_translate(f, nil, flags | NVMTL_AIR_NIR_NO_ORACLE | NVMTL_AIR_NIR_REFLECT |
                                     (g_air_nir_v11 ? NVMTL_AIR_NIR_REFLECT_ONLY : 0), local, nil, nil, NULL, NULL, 0, 0, &res);
    }
    if (warm && tail && clock_gettime_nsec_np(CLOCK_MONOTONIC_RAW) - t0 >= nvmtl_fcwarm_record_ns())
        nvmtl_nirwarm_record(ad, @"nrf1", tail);
    NSString *kpath = nil, *kmemo = nil;
    if (kernel) nvmtl_air_nir_key(f, nil, flags, local, nil, nil, nil, NULL, &kpath, &kmemo);
    NSDictionary *d = nil;
    NSString *no = nil;
    if (st == NVMTL_AIR_NIR_OK) {
        static NSString *const stages[3] = { @"kernel", @"vertex", @"fragment" };
        if (res.stage > 2 || ![stages[res.stage] isEqualToString:f->_stage ?: @""]) no = @"it is not the stage it was made as";
        else if (!res.reflection) no = [NSString stringWithFormat:@"the frontend does not reflect it: %s", res.reflection_why];
        else {
            d = [NSJSONSerialization JSONObjectWithData:[NSData dataWithBytesNoCopy:res.reflection length:res.reflection_size freeWhenDone:NO]
                                                options:0 error:NULL];
            if (![d isKindOfClass:[NSDictionary class]] || !d.count) { d = nil; no = @"its reflection does not parse"; }
        }
        // round 24 (version 14): a buffer passed only to helpers that do not read it is reflected Unused or not by the
        // translator's own inliner, which the frontend does not copy: its reflection is the translator's (reflection
        // only; the function's NIR stays the frontend's). If that reflection cannot be had, the frontend's is used, as
        // before this round, and the log says so.
        if (d && res.size >= offsetof(struct nvmtl_air_nir_result, resource_flags) + sizeof res.resource_flags &&
            (res.resource_flags & NVMTL_AIR_NIR_RES_REFLECT_ACCESS)) {
            extern NSData *nvmtl_translator_reflection(NVMTLFunction *f, char *e, size_t elen);
            char te[512] = { 0 };
            NSData *tj = nvmtl_translator_reflection(f, te, sizeof te);
            NSDictionary *td = tj.length ? [NSJSONSerialization JSONObjectWithData:tj options:0 error:NULL] : nil;
            if ([td isKindOfClass:[NSDictionary class]] && td.count) {
                d = td;
                free(res.reflection);
                res.reflection = malloc(tj.length);
                if (res.reflection) { memcpy(res.reflection, tj.bytes, tj.length); res.reflection_size = tj.length; }
                else res.reflection_size = 0;
                nvmtl_air_nir_line("air-nir: %s %s: its reflection is the translator's (a buffer passed only to helpers that do "
                                   "not read it); its NIR is the frontend's", f->_stage.UTF8String ?: "?", f->_fname.UTF8String ?: "?");
            } else
                nvmtl_air_nir_line("air-nir: %s %s: the translator's reflection could not be had (%s): the frontend's is used, "
                                   "and a buffer's access may differ from the translator's", f->_stage.UTF8String ?: "?",
                                   f->_fname.UTF8String ?: "?", te[0] ? te : "?");
        }
        if (kernel && res.nir && !(res.resource_flags & NVMTL_AIR_NIR_RES_NO_PIPELINE) && !addresses) {
            void *data = NULL; size_t n = 0;
            if (!pnvk_air_nir_serialize(res.nir, &data, &n) && data && n) nvmtl_air_nir_store(kpath, kmemo, NVMTL_AIR_NIR_OK, &res, data, n);
            free(data);
        }
        if (d) {
            NSMutableData *ent = [NSMutableData dataWithBytes:"R" length:1];
            [ent appendBytes:res.reflection length:res.reflection_size];
            if (memoKey) [nvmtl_memo() setObject:ent forKey:memoKey cost:ent.length];
            if (path) { NSString *file = [path copy]; nvmtl_cache_io(^{ (void)nvmtl_cache_write(file, ent); }); }
        }
    } else {
        no = @(res.message[0] ? res.message : "the frontend said no");
        if (kernel && !addresses && (st == NVMTL_AIR_NIR_UNSUPPORTED || st == NVMTL_AIR_NIR_BAD_AIR)) nvmtl_air_nir_store(kpath, kmemo, st, &res, NULL, 0);
    }
    if (no && (st == NVMTL_AIR_NIR_OK || st == NVMTL_AIR_NIR_UNSUPPORTED || st == NVMTL_AIR_NIR_BAD_AIR)) {
        NSMutableData *ent = [NSMutableData dataWithBytes:"N" length:1];
        [ent appendData:[no dataUsingEncoding:NSUTF8StringEncoding] ?: [NSData data]];
        if (memoKey) [nvmtl_memo() setObject:ent forKey:memoKey cost:ent.length];
        if (path) { NSString *file = [path copy]; nvmtl_cache_io(^{ (void)nvmtl_cache_write(file, ent); }); }
    }
    if (res.nir) pnvk_air_nir_free(res.nir);
    free(res.reflection);
    free(res.no_oracle);
    if (no) *why = no;
    return d;
}

// First road entry of this AIR text in this process: every recorded sibling whose entry is missing, made in the
// background. mine is the caller's own entry, left to the caller.
static void nvmtl_nirwarm_kick(NVMTLFunction *f, NSString *mine) {
    NSString *file = nvmtl_nirwarm_records_path();
    NVMTLAirDigest *ad = f->_air ? nvmtl_air_state(f->_air) : nil;
    if (!file || !ad || !nvmtl_fcwarm_on() || g_nirwarm_job) return;
    NSString *hex = nvmtl_fcwarm_air_hex(ad);
    NSMutableArray<NSString *> *lines = [NSMutableArray array];
    os_unfair_lock_lock(&gFcWarmLock);
    nvmtl_nirwarm_load_locked(file);
    if (![gNirWarmKicked containsObject:hex]) {
        [gNirWarmKicked addObject:hex];
        for (NSString *line in gNirWarmRecorded) if ([line hasPrefix:hex]) [lines addObject:line];
    }
    os_unfair_lock_unlock(&gFcWarmLock);
    unsigned queued = 0;
    for (NSString *line in lines) {
        NSString *kind = [line substringWithRange:NSMakeRange(65, 4)];
        NSData *tail = [[NSData alloc] initWithBase64EncodedString:[line substringFromIndex:70] options:0];
        NSMutableDictionary *k = tail ? [[NSJSONSerialization JSONObjectWithData:tail options:NSJSONReadingMutableContainers error:NULL] mutableCopy] : nil;
        if (![k isKindOfClass:[NSDictionary class]] || ![k[@"entry"] isKindOfClass:[NSString class]] ||
            ![k[@"constants"] isKindOfClass:[NSDictionary class]] || !(([kind isEqualToString:@"nir1"]) || [kind isEqualToString:@"nrf1"]))
            continue;
        k[@"ids"] = g_air_nir_ids ?: @"";   // this NVK's and LLVM's identity, as a live miss keys it now
        NSData *now = [NSJSONSerialization dataWithJSONObject:k options:NSJSONWritingSortedKeys error:NULL];
        NSString *path = now ? nvmtl_roadcache_path_air(ad, now, kind) : nil;
        if (!path || [path isEqualToString:mine] || [[NSFileManager defaultManager] fileExistsAtPath:path]) continue;
        NVMTLFunction *tf = [NVMTLFunction new];
        tf->_air = f->_air; tf->_fname = k[@"entry"]; tf->_fc = k[@"constants"];
        NSString *expect = path;
        // round 13: a recorded set whose making killed a process before is not made in the background again
        char wid[33]; nvmtl_compile_id(tf, nil, wid);
        if (nvmtl_compile_left(wid, "nir", NULL, 0)) continue;
        NSString *wwhat = [NSString stringWithFormat:@"warm-up %@ %@", kind, tf->_fname];
        NSString *widS = @(wid);
        void (^work)(void);
        if ([kind isEqualToString:@"nrf1"]) {
            if (![k[@"stage"] isKindOfClass:[NSString class]]) continue;
            tf->_stage = k[@"stage"];
            work = ^{
                char wmark[PATH_MAX];
                nvmtl_compile_mark(widS.UTF8String, "nir", wwhat.UTF8String, wmark);
                g_nirwarm_job = 1;
                NSString *no = nil;
                (void)nvmtl_air_nir_function_reflection(tf, &no);
                g_nirwarm_job = 0;
                nvmtl_compile_unmark(wmark);
                os_unfair_lock_lock(&gFcWarmLock); [gNirWarmMade addObject:expect]; os_unfair_lock_unlock(&gFcWarmLock);
            };
        } else {
            NSArray *size = [k[@"size"] isKindOfClass:[NSArray class]] && [k[@"size"] count] == 3 ? k[@"size"] : nil;
            NSDictionary *vy = [k[@"varyings"] isKindOfClass:[NSDictionary class]] ? k[@"varyings"] : nil;
            NSDictionary *tg = [k[@"threadgroup"] isKindOfClass:[NSDictionary class]] ? k[@"threadgroup"] : nil;
            NSDictionary *sm = [k[@"samplers"] isKindOfClass:[NSDictionary class]] ? k[@"samplers"] : nil;
            if (!size || ![k[@"flags"] isKindOfClass:[NSNumber class]] || (vy && ![k[@"stage"] isKindOfClass:[NSString class]])) continue;
            NSMutableDictionary *stageKey = vy ? [NSMutableDictionary dictionary] : nil;
            for (NSString *sk in @[ @"stage", @"vertex_descriptor", @"tess", @"a8" ]) if (vy && k[sk]) stageKey[sk] = k[sk];
            tf->_stage = vy ? k[@"stage"] : @"kernel";
            const uint32_t flags = [k[@"flags"] unsignedIntValue];
            __block struct nvmtl_air_nir_kept kept; memset(&kept, 0, sizeof kept);
            const BOOL desc = (flags & NVMTL_AIR_NIR_DESCRIPTORS) && [k[@"descriptors"] isKindOfClass:[NSNumber class]];
            if (desc) {
                kept.mask = [k[@"descriptors"] unsignedIntValue]; kept.guarded = [k[@"descriptor_guarded"] unsignedIntValue];
                NSArray *bits = [k[@"descriptor_bits"] isKindOfClass:[NSArray class]] ? k[@"descriptor_bits"] : @[];
                for (NSUInteger i = 0; i < bits.count && i < 32; i++) kept.bits[i] = (uint8_t)[bits[i] unsignedIntValue];
            }
            const uint32_t l0 = [size[0] unsignedIntValue], l1 = [size[1] unsignedIntValue], l2 = [size[2] unsignedIntValue];
            work = ^{
                const uint32_t local[3] = { l0, l1, l2 };
                struct nvmtl_air_nir_result res; void *nir = NULL; NSString *no = nil, *p = nil, *m = nil; BOOL hit = NO;
                memset(&res, 0, sizeof res); res.size = sizeof res;
                char wmark[PATH_MAX];
                nvmtl_compile_mark(widS.UTF8String, "nir", wwhat.UTF8String, wmark);
                g_nirwarm_job = 1;
                (void)nvmtl_air_nir_shader_with(tf, tg, flags, local, vy, stageKey, sm.count ? sm : nil, desc ? &kept : NULL, &res, &nir,
                                                &no, &p, &m, &hit);
                g_nirwarm_job = 0;
                nvmtl_compile_unmark(wmark);
                if (nir) pnvk_air_nir_free(nir);
                if (res.nir) pnvk_air_nir_free(res.nir);
                free(res.reflection);
                if (![p isEqualToString:expect]) { nvlog("air-nir warm-up: a recorded entry of %s no longer keys as it was recorded", tf->_fname.UTF8String ?: "?"); return; }
                os_unfair_lock_lock(&gFcWarmLock); [gNirWarmMade addObject:expect]; os_unfair_lock_unlock(&gFcWarmLock);
            };
        }
        if (nvmtl_fcwarm_enqueue(path, work)) queued++;
    }
    if (queued) {
        atomic_fetch_add(&gNirWarmQueued, queued);
        nvlog("air-nir warm-up: %u recorded entr%s of %s made in the background", queued, queued == 1 ? "y" : "ies",
              f->_fname.UTF8String ?: "?");
    }
}

// Every key path where the frontend's reflection (fe) differs from the translator's (tr), the frontend's keys only; the
// bindings are matched as a set, the translator's BufferAddressTable left out (nothing in the plugin reads it).
// tools/air-nir/sweep.py --reflect compares the same way.
static NSArray *nvmtl_air_nir_refl_sorted(NSArray *a)
{
    return [a sortedArrayUsingComparator:^NSComparisonResult(NSDictionary *x, NSDictionary *y) {
        NSString *(^key)(NSDictionary *) = ^NSString *(NSDictionary *b) {
            id d = [b isKindOfClass:[NSDictionary class]] ? b[@"descriptor"] : nil;
            return [NSString stringWithFormat:@"%@|%08ld|%08ld|%08ld", [b isKindOfClass:[NSDictionary class]] ? b[@"kind"] : @"",
                    [b[@"metal_index"] isKindOfClass:[NSNumber class]] ? [b[@"metal_index"] longValue] : -1L,
                    [b[@"param_index"] isKindOfClass:[NSNumber class]] ? [b[@"param_index"] longValue] : -1L,
                    [d isKindOfClass:[NSDictionary class]] && [d[@"binding"] isKindOfClass:[NSNumber class]] ? [d[@"binding"] longValue] : -1L]; };
        return [key(x) compare:key(y)]; }];
}
static void nvmtl_air_nir_refl_compare(id fe, id tr, NSString *path, NSMutableOrderedSet *out)
{
    if ([fe isKindOfClass:[NSDictionary class]]) {
        if (![tr isKindOfClass:[NSDictionary class]]) { [out addObject:path.length ? path : @"(top)"]; return; }
        for (NSString *k in fe) {
            if ([k isEqualToString:@"reflection_source"] || [k hasPrefix:@"air_nir_"]) continue;   // the frontend's own notes
            nvmtl_air_nir_refl_compare(fe[k], tr[k], path.length ? [path stringByAppendingFormat:@".%@", k] : k, out);
        }
        return;
    }
    if ([fe isKindOfClass:[NSArray class]]) {
        if (![tr isKindOfClass:[NSArray class]]) { [out addObject:path]; return; }
        NSArray *a = fe, *b = tr;
        if ([path isEqualToString:@"bindings"]) {
            b = [b filteredArrayUsingPredicate:[NSPredicate predicateWithBlock:^BOOL(id o, NSDictionary *u) {
                return !([o isKindOfClass:[NSDictionary class]] && [o[@"kind"] isEqual:@"BufferAddressTable"]); }]];
            a = nvmtl_air_nir_refl_sorted(a); b = nvmtl_air_nir_refl_sorted(b);
        }
        if (a.count != b.count) { [out addObject:[path stringByAppendingString:@"#count"]]; return; }
        for (NSUInteger i = 0; i < a.count; i++) nvmtl_air_nir_refl_compare(a[i], b[i], [path stringByAppendingString:@"[]"], out);
        return;
    }
    if ([fe isKindOfClass:[NSNumber class]] && [tr isKindOfClass:[NSNumber class]]) {
        const double x = [fe doubleValue], y = [tr doubleValue];
        if (x != y && fabs(x - y) > 1e-6 * fmax(1.0, fmax(fabs(x), fabs(y)))) [out addObject:path];
        return;
    }
    if (!(fe == tr || [fe isEqual:tr])) [out addObject:path];
}

// The check run (NVMTL_AIR_NIR_REFL_CHECK=1, development builds): f was made as before; its reflection by the frontend
// against the translator's, and its default threadgroup size against its SPIR-V's, one line per function
void nvmtl_air_nir_refl_check(NVMTLFunction *f)
{
    if (!nvmtl_air_nir_refl_check_on() || !f || !f->_air.length || !nvmtl_air_nir_on()) return;
    if (![f->_stage isEqualToString:@"kernel"] && ![f->_stage isEqualToString:@"vertex"] && ![f->_stage isEqualToString:@"fragment"]) return;
    @autoreleasepool {
        NSString *why = nil;
        NSDictionary *fe = nvmtl_air_nir_function_reflection(f, &why);
        if (!fe) { nvmtl_air_nir_line("air-nir: reflection check %s: not compared, %s", f->_fname.UTF8String ?: "?", why.UTF8String ?: "?"); return; }
        char e[512] = { 0 };
        NSData *d = (nvmtl_xlate_ready() && xlate_refl) ? nvmtl_reflect_air_cached(f, f->_air, f->_stage, e, sizeof e) : nil;
        NSDictionary *tr = d ? [NSJSONSerialization JSONObjectWithData:d options:0 error:NULL] : nil;
        if (![tr isKindOfClass:[NSDictionary class]]) { nvmtl_air_nir_line("air-nir: reflection check %s: the translator gives none (%s)", f->_fname.UTF8String ?: "?", e); return; }
        NSMutableOrderedSet *diff = [NSMutableOrderedSet orderedSet];
        nvmtl_air_nir_refl_compare(fe, tr, @"", diff);
        NSString *local = @"";
        uint32_t s[3];
        NSArray *ls = fe[@"local_size"];
        if ([f->_stage isEqualToString:@"kernel"] && [ls isKindOfClass:[NSArray class]] && ls.count == 3) {
            const int seeded = f->_spirv.length >= 20 && nvmtl_cvar_seed_size((const uint32_t *)f->_spirv.bytes, f->_spirv.length / 4, s);
            if (!seeded || s[0] != [ls[0] unsignedIntValue] || s[1] != [ls[1] unsignedIntValue] || s[2] != [ls[2] unsignedIntValue])
                local = seeded ? [NSString stringWithFormat:@"; SPIR-V default size %ux%ux%u, the frontend's %@x%@x%@", s[0], s[1], s[2], ls[0], ls[1], ls[2]]
                               : @"; the SPIR-V has no default size (its creation pipeline is 1x1x1)";
        }
        nvmtl_air_nir_line("air-nir: reflection check %s (%s): %s%s%s", f->_fname.UTF8String ?: "?", f->_stage.UTF8String ?: "?",
                           diff.count ? "DIFFERENT at " : "equal", diff.count ? [diff.array componentsJoinedByString:@" "].UTF8String : "",
                           local.UTF8String);
    }
}

// Whether newFunctionWithName: leaves the translator out of f (see above). YES: f has the frontend's reflection and its
// SPIR-V is made when something needs it.
// round 29: the measure's reason for a function newFunctionWithName: makes with the translator before the frontend is asked
static BOOL nvmtl_air_nir_lazy_no(NVMTLFunction *f, NSString *why)
{
    if (f) { char saved[1024]; nvmtl_ntx_context(f->_stage, f->_fname, [@"made with the translator at newFunctionWithName: " stringByAppendingString:why], saved); }
    return NO;
}
BOOL nvmtl_air_nir_lazy(NVMTLFunction *f)
{
    if (!f || !f->_air.length) return NO;
    nvmtl_ntx_function(f->_stage, f->_fname);   // round 29: the measure's count (round 31: the production path's too, development plugins)
    if (nvmtl_air_nir_refl_check_on() || g_app_profile || getenv("NVMTL_BDA_PROBE_FILE"))
        return nvmtl_air_nir_lazy_no(f, @"(a reflection check, an application profile or the address probe reads its SPIR-V)");
    if (![f->_stage isEqualToString:@"kernel"] && ![f->_stage isEqualToString:@"vertex"] && ![f->_stage isEqualToString:@"fragment"])
        return nvmtl_air_nir_lazy_no(f, [NSString stringWithFormat:@"(a %@ function is not asked of the frontend there)", f->_stage ?: @"?"]);
    // OpenCL's (AMOGL): a by-value constant argument or an __entry_ wrapper, deferred to newFunctionWithPluginData as before
    if ([f->_fname hasPrefix:@"__entry_"] || [f->_air rangeOfString:@"!\"air.constant\"" options:NSLiteralSearch].location != NSNotFound)
        return nvmtl_air_nir_lazy_no(f, @"(OpenCL: a by-value constant argument or an __entry_ wrapper)");
    if (!nvmtl_air_nir_on() || !g_air_nir_v5) return nvmtl_air_nir_lazy_no(f, @"(the road is off)");
    const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    NSString *why = nil;
    NSDictionary *d = nil;
    // round 13: behind the function's crash marker (nvmtl_compile_mark); a function whose marker was left is made with
    // the translator, and its pipelines take the SPIR-V road
    char id[33], who[256], mark[PATH_MAX];
    nvmtl_compile_id(f, nil, id);
    NSString *what = [NSString stringWithFormat:@"function %@", f->_fname ?: @"?"];
    if (nvmtl_compile_left(id, "nir", who, sizeof who)) {
        nvmtl_compile_said(id, "nir", what.UTF8String, who, "it is made with the translator and its pipelines take the SPIR-V road");
        return nvmtl_air_nir_lazy_no(f, @"(its crash marker was left)");
    }
    nvmtl_compile_mark(id, "nir", what.UTF8String, mark);
    @autoreleasepool { d = nvmtl_air_nir_function_reflection(f, &why); }
    nvmtl_compile_unmark(mark);
    const uint64_t ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0;
    if (!d) {
        nvmtl_air_nir_line("air-nir: %s %s is made with the translator: %s", f->_stage.UTF8String ?: "?", f->_fname.UTF8String ?: "?",
                           why.UTF8String ?: "?");
        // round 29: the measure's reason for the translation newFunctionWithName: asks next (a context for this function only)
        { char saved[1024]; nvmtl_ntx_context(f->_stage, f->_fname, [NSString stringWithFormat:@"made with the translator at "
                                                  "newFunctionWithName: (the frontend does not reflect it): %@", why ?: @"?"], saved); }
        // round 15: a linked function (nvmtl_link_stage's text) is made with the translator at the link, not at newFunctionWithName:
        nvmtl_air_nir_spirv_notice(f->_stage.UTF8String, f->_fname, [(f->_linkedAir ? @"made with the translator at the link: " : @"made with the translator at newFunctionWithName: ") stringByAppendingString:why ?: @"?"]);
        return NO;
    }
    f->_spirv = nil; f->_spirvLazy = YES; f->_nrefl = d; f->_refl = d;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ atexit(nvmtl_air_nir_lazy_report); });
    atomic_fetch_add(&g_lazy_ns, ns);
    const unsigned long long n = atomic_fetch_add(&g_lazy_made, 1) + 1;
    if (!(n & (n - 1)))
        nvmtl_air_nir_line("air-nir: %llu function(s) made without the translator so far (%s %s: %.2f ms)", n, f->_stage.UTF8String ?: "?",
                           f->_fname.UTF8String ?: "?", (double)ns / 1e6);
    return YES;
}

// f's SPIR-V: made now, the first time something needs it, when newFunctionWithName: left the translator out, exactly as it
// would have made it (nvmtlEntrySpirv, or nvmtl_translate_with_fc_cached with the constants); why says what needs it
NSData *nvmtl_function_spirv(NVMTLFunction *f, const char *why)
{
    if (!f) return nil;
    @synchronized (f) {
        if (!f->_spirvLazy) return f->_spirv;
        // round 29: the measure (NVMTL_AIR_NIR_NO_TRANSLATOR=1, development plugins): its SPIR-V is not made
        if (nvmtl_ntx_blocked(NVMTL_NTX_SPIRV, f->_stage, f->_fname, [NSString stringWithFormat:@"its SPIR-V after the road took it: %s", why ?: "?"], f->_air))
            return nil;
        const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        NSData *spv = nil; NSString *e = nil;
        if (f->_tileText) {              // round 19: a tile function's rewrite, as its tile pipeline translated it before
            spv = nvmtl_tile_kernel_spirv(f->_air, f->_fc, &e);
        } else if (f->_meshText) {       // round 20: a mesh pipeline's lowered stage, as nvmtlMeshVariant translated it before
            spv = [f->_stage isEqualToString:@"vertex"] ? nvmtl_mesh_translate(f->_air, @"vertex", &e)
                                                        : nvmtl_mesh_translate_fc(f->_air, @"kernel", f->_fc, &e);
        } else if (f->_stageInWords.length) {   // round 13: a stage-in kernel's SPIR-V reads its layout
            NSError *se = nil;
            spv = nvmtl_stage_in_spirv(f, f->_stageInWords, &se);
            e = se.localizedDescription;
        } else if (f->_linkedAir) {      // round 13: a linked function's, as nvmtl_link_stage translated it
            NSArray *keys = [(f->_fc ?: @{}).allKeys sortedArrayUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
                return a.integerValue < b.integerValue ? NSOrderedAscending : a.integerValue > b.integerValue ? NSOrderedDescending : NSOrderedSame; }];
            const NSUInteger n = keys.count;
            uint32_t *idx = calloc(n ? n : 1, sizeof *idx), *sz = calloc(n ? n : 1, sizeof *sz);
            uint8_t (*bytes)[16] = calloc(n ? n : 1, 16); const uint8_t **pay = calloc(n ? n : 1, sizeof *pay);
            BOOL ok = idx && sz && bytes && pay;
            for (NSUInteger k = 0; ok && k < n; k++) {
                NSArray *a = f->_fc[keys[k]];
                if (![a isKindOfClass:[NSArray class]] || !a.count || a.count > 16) { ok = NO; break; }
                idx[k] = (uint32_t)[keys[k] integerValue]; sz[k] = (uint32_t)a.count;
                for (NSUInteger j = 0; j < a.count; j++) bytes[k][j] = (uint8_t)[a[j] unsignedCharValue];
                pay[k] = bytes[k];
            }
            if (ok) spv = nvmtl_translate_link_cached(f->_air, f->_stage, idx, sz, pay, n, &e);
            else e = @"a constant of the link cannot be carried";
            free(idx); free(sz); free(bytes); free(pay);
        } else if (f->_fc.count) {
            NSArray *keys = [f->_fc.allKeys sortedArrayUsingComparator:^NSComparisonResult(NSString *a, NSString *b) {
                return a.integerValue < b.integerValue ? NSOrderedAscending : a.integerValue > b.integerValue ? NSOrderedDescending : NSOrderedSame; }];
            const NSUInteger n = keys.count;
            NSMutableData *packed = [NSMutableData dataWithLength:n * (2 * sizeof(uint32_t) + sizeof(uint8_t *))];
            NSMutableData *bytes = [NSMutableData data];
            uint32_t *idx = packed.mutableBytes, *sz = idx + n;
            const uint8_t **pay = (const uint8_t **)(sz + n);
            NSMutableArray *offs = [NSMutableArray arrayWithCapacity:n];
            for (NSUInteger k = 0; k < n; k++) {
                NSArray *a = f->_fc[keys[k]];
                idx[k] = (uint32_t)[keys[k] integerValue]; sz[k] = (uint32_t)a.count; [offs addObject:@(bytes.length)];
                for (NSNumber *b in a) { const uint8_t v = (uint8_t)b.unsignedCharValue; [bytes appendBytes:&v length:1]; }
            }
            for (NSUInteger k = 0; k < n; k++) pay[k] = (const uint8_t *)bytes.bytes + [offs[k] unsignedLongValue];
            nvmtl_fc_expect_link(1);
            // round 14: the road took this function (its reflection is the frontend's), so the warm-up of its recorded
            // constant sets is the road's (nvmtl_nirwarm_kick at its reflection and at its pipelines' stages): its
            // siblings' SPIR-V is not warmed for the one pipeline that needs SPIR-V
            const int quiet = g_fcwarm_quiet; g_fcwarm_quiet = 1;
            spv = nvmtl_translate_with_fc_cached(f->_air, f->_stage, f->_fname, f->_fc, idx, sz, pay, n, &e);
            g_fcwarm_quiet = quiet;
            nvmtl_fc_expect_link(0);
        } else if ([f->_lib isKindOfClass:[NVMTLLibrary class]]) {
            NSError *err = nil;
            spv = [(NVMTLLibrary *)f->_lib nvmtlEntrySpirv:f->_fname error:&err];
            e = err.localizedDescription;
        } else e = @"the function keeps no library to translate it from";
        f->_spirv = spv; f->_spirvLazy = NO;
        const uint64_t ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0;
        atomic_fetch_add(&g_lazy_spirv, 1); atomic_fetch_add(&g_lazy_spirv_ns, ns);
        nvmtl_air_nir_spirv_notice(f->_stage.UTF8String, f->_fname, [NSString stringWithFormat:@"its SPIR-V made after the road took it: %s", why ?: "?"]);
        if (spv) nvmtl_air_nir_line("air-nir: %s %s translated to SPIR-V now (%.2f ms): %s", f->_stage.UTF8String ?: "?",
                                    f->_fname.UTF8String ?: "?", (double)ns / 1e6, why ?: "?");
        else nvlog("air-nir: %s %s does NOT translate to SPIR-V (%s), which %s needed: %s", f->_stage.UTF8String ?: "?",
                   f->_fname.UTF8String ?: "?", e.UTF8String ?: "?", why ?: "?", "its pipeline fails as newFunctionWithName: would have");
        return f->_spirv;
    }
}

// The stages of a render pipeline on the road for a draw that binds pixel-coordinate samplers (vS, fS: slot to the
// translator's state names): copies of vf and ff whose requests carry the samplers' state words, which only the road
// makes (_roadOnly). nil and *why when a state cannot be carried, or when no stage has AIR.
NSArray *nvmtl_air_nir_sampler_stages(NVMTLFunction *vf, NVMTLFunction *ff, NSDictionary *vS, NSDictionary *fS, NSString **why)
{
    if (!vf || !ff || !vf->_air.length || !ff->_air.length) { if (why) *why = @"a stage has no AIR"; return nil; }
    if (!nvmtl_air_nir_on() || !g_air_nir_v5) { if (why) *why = @"this NVK's frontend takes no sampler state (older than version 5)"; return nil; }
    NSDictionary *vw = vS.count ? nvmtl_air_nir_sampler_words_all(vS, why) : @{}, *fw = fS.count ? nvmtl_air_nir_sampler_words_all(fS, why) : @{};
    if (!vw || !fw) return nil;
    NVMTLFunction *(^copy)(NVMTLFunction *, NSDictionary *) = ^NVMTLFunction *(NVMTLFunction *s, NSDictionary *w) {
        NVMTLFunction *c = [NVMTLFunction new];
        c->_spirv = s->_spirv; c->_spirvLazy = NO; c->_fname = s->_fname; c->_stage = s->_stage; c->_air = s->_air; c->_fc = s->_fc;
        c->_lib = s->_lib; c->_fcv = s->_fcv; c->_refl = s->_refl; c->_nrefl = s->_nrefl; c->_airNames = s->_airNames;
        c->_arguments = s->_arguments; c->_embedded = s->_embedded; c->_specName = s->_specName;
        c->_samplerStates = w.count ? w : nil; c->_roadOnly = YES;
        return c; };
    return @[ copy(vf, vw), copy(ff, fw) ];
}
