/*
 * NullMoth NVIDIA driver for macOS
 * Copyright (c) 2026 NullMoth Systems.
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 */

#include "nvmtl_schedule_policy.h"
#include "nvmtl_fast_flush.h"
#include "nvmtl_cb_lean.h"

@interface NVMTLQueueReservation : NSObject { @public __weak NVMTLCommandBuffer *buffer; } @end
@implementation NVMTLQueueReservation @end
@interface NVMTLSubmissionPart : NSObject {
@public
    nvk_cmdbuf commands;
    NSSet *resources, *surfaces;
    NSArray *scratch;
    id waitEvent, signalEvent;
    uint64_t value;
    unsigned encoders;
    NSArray *signals;
    nvmtl_inflight *inflight;
    int aheadFailed;
    BOOL waitFolded;
    BOOL aheadEmpty;
    BOOL claimed;
    NSArray<NVMTLBuffer *> *copyInputs;
    BOOL copyInputsPrepared, hasHostCopies;
    NSArray<NVMTLBuffer *> *hostReads;   // caller copies this part only reads (nvmtl_prepare_submission_copies)
    BOOL holdsSchedule;                  // a surface it writes holds "scheduled" until it is published (the seal)
}
@end
static _Atomic unsigned gsub_inflight;
static _Atomic unsigned long long gsub_ahead, gsub_peak;
static NSMutableArray *nvmtl_quarantined_parts;
static int nvmtl_gsub_finish(NVMTLSubmissionPart *part) {
    nvmtl_inflight *const f = part->inflight;
    part->inflight = NULL;
    const int r = nvmtl_vk_submit_finish(f);
    atomic_fetch_sub(&gsub_inflight, 1);
    if (r == 0) nvmtl_vk_inflight_free(f);
    return r;
}
@interface NVMTLPendingSurfaceWrite : NSObject {
@public __weak NVMTLCommandBuffer *buffer; __weak NVMTLTexture *texture; uint32_t seed;
}
@end
@implementation NVMTLPendingSurfaceWrite @end
// Queue keys and command-buffer references are weak. An abandoned recording is
// never registered; completion removes committed entries without retaining VRAM.
static NSMapTable *nvmtl_surface_writers;
// surface id and plane in one tagged NSNumber: no allocation on the per-bind path (it was a formatted string)
static id nvmtl_surface_writer_key(NVMTLTexture *t) {
    return @(((unsigned long long)IOSurfaceGetID(t->_surf) << 8) | ((unsigned long long)t->_plane & 0xff));
}
static BOOL nvmtl_surface_pending_write(NVMTLCommandBuffer *cb, NVMTLTexture *t) {
    if (!cb || !t || !t->_surf) return NO;
    @synchronized ([NVMTLCommandBuffer class]) {
        id key = nvmtl_surface_writer_key(t);
        for (id queue in nvmtl_surface_writers.keyEnumerator) {
            NSDictionary *writes = [nvmtl_surface_writers objectForKey:queue];
            NVMTLPendingSurfaceWrite *write = writes[key];
            NVMTLCommandBuffer *writer = write ? write->buffer : nil;
            NVMTLTexture *backing = write ? write->texture : nil;
            // two direct imports of the family's VRAM are one backing; a tiled image of a Managed wrapper is its own
            const BOOL sameBacking = backing && (backing == t || (backing->_vramOn && t->_vramOn && !backing->_surfaceLinear.img && !t->_surfaceLinear.img));
            if (writer && writer != cb && sameBacking && write->seed == IOSurfaceGetSeed(t->_surf)) return YES;
        }
        return NO;
    }
}
static void nvmtl_surface_register_writes(NVMTLCommandBuffer *cb) {
    // The same lock as pending_write and finish_writes, taken here too: the map is shared with the completion thread, and
    // its one caller holding this (recursive) lock today must not be what keeps WindowServer's heap intact.
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!nvmtl_surface_writers) nvmtl_surface_writers = [NSMapTable weakToStrongObjectsMapTable];
        NSMutableDictionary *writes = [nvmtl_surface_writers objectForKey:cb->_queue];
        for (NVMTLSubmissionPart *part in cb->_parts) for (NVMTLTexture *t in part->surfaces) {
            if (!t->_surf) continue;
            if (!writes) { writes = [NSMutableDictionary new]; [nvmtl_surface_writers setObject:writes forKey:cb->_queue]; }
            NVMTLPendingSurfaceWrite *write = [NVMTLPendingSurfaceWrite new];
            write->buffer = cb; write->texture = t; write->seed = IOSurfaceGetSeed(t->_surf);
            writes[nvmtl_surface_writer_key(t)] = write;
        }
    }
}
// WindowServer frame completion, with NVAccel's nvSurfGpuEscape: each surface a WindowServer command buffer renders is
// marked pending when it commits and ready when the GPU has finished it, and the swap waits for that in the kernel, off
// WindowServer's thread (NVIDIA completes flips on the display's flip event, never in the compositor). The marks go
// through NVK's surface escape because WindowServer's sandbox denies sysctl writes. A mark the kernel does not take (an
// older NVAccel, debug.nvaccel_surface_gpu_on=0) keeps WindowServer's own wait; that answer is re-read every second.
static _Atomic int nvmtl_ws_marks_on = -1;
static _Atomic uint64_t nvmtl_ws_marks_checked;
static BOOL nvmtl_ws_kernel_waits(void) {
    static int ws = -1;
    if (ws < 0) ws = getprogname() && !strcmp(getprogname(), "WindowServer") && !getenv("NVMTL_WS_WAIT_COMPLETION");
    if (!ws) return NO;
    const uint64_t now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    if (atomic_load(&nvmtl_ws_marks_on) < 0 || now - atomic_load(&nvmtl_ws_marks_checked) > 1000000000ull) {
        const int on = nvmtl_vk_surface_gpu_mark(0, 0) == 0;   // surface 0: a probe the kernel answers and ignores
        if (on != atomic_exchange(&nvmtl_ws_marks_on, on))
            nvlog("WindowServer frame completion: %s", on ? "the swap waits in NVAccel (no composite wait here)" : "waiting for each composite here");
        atomic_store(&nvmtl_ws_marks_checked, now);
    }
    return atomic_load(&nvmtl_ws_marks_on) == 1;
}
static const void *const nvmtl_ws_marks_key = &nvmtl_ws_marks_key;
static void nvmtl_ws_mark(uint32_t sid, BOOL pending) { (void)nvmtl_vk_surface_gpu_mark(sid, pending); }
// Marking WindowServer's surfaces newest in VRAM at commit is only safe when NVAccel's page-off waits for a pending
// surface (NVAccelSurfaceWait). Without that wait a CPU lock or a copied present pages the surface off while the GPU
// is still drawing it: blank window panes, a torn band, a Dock without its icons. Such an accelerator (a package that
// pairs this plugin with an older one) keeps the ordering it was built for: the surface is marked newest after the GPU
// has finished, and the pending marks are released when the whole command buffer has. Read once per process.
static BOOL nvmtl_ws_surface_wait(void) {
    static int on = -1;
    if (on < 0) {
        on = nvmtl_vk_accel_surface_wait() ? 1 : 0;
        nvlog("WindowServer surfaces: %s", on ? "marked newest in VRAM at commit (NVAccel's page-off waits for the GPU)"
                                              : "marked newest after the GPU finishes (NVAccel's page-off does not wait)");
    }
    return on == 1;
}
// What one WindowServer command buffer holds: the surfaces it marked pending in the kernel, and the textures whose shared
// VRAM its commit marked newest. early is fixed at commit (nvmtl_ws_surface_wait): the marks are released part by part.
@interface NVMTLSurfaceHolds : NSObject { @public NSMutableSet *ids; NSSet *dirtied; BOOL early; uint64_t fence; } @end
@implementation NVMTLSurfaceHolds @end
// A texture whose part has landed while its surface is still held, published by the holder that releases it last.
// dirtied: the commit marked its VRAM newest, so publication is bookkeeping only (nvmtlSurfaceOutDirtied:).
@interface NVMTLDeferredPublication : NSObject { @public NVMTLTexture *texture; BOOL dirtied; __weak NVMTLCommandBuffer *owner; } @end
@implementation NVMTLDeferredPublication @end
// The kernel keeps one pending bit per surface, with no owner. WindowServer commits overlapping command buffers that
// write the same surface, so the holders are counted here and the kernel mark is released only when the last of them has
// finished with it; an older command buffer finishing first would otherwise release a surface the newer one still writes.
// With the early ordering nothing is published while its surface is still held. A dirtied texture's bookkeeping would
// call the surface current with another write in flight; a full publication (a private copy, or a texture whose commit
// mark was refused) locks the surface, and that lock's page-off would wait for a mark only this completion thread can
// release. Those textures wait in nvmtl_ws_deferred for the holder that releases the surface last.
// The lock is its own, never the command-buffer class lock, and nothing that can wait for the accelerator runs under it:
// a page-off waiting for a mark holds the accelerator lock, and the release it waits for must always get through.
static NSCountedSet *nvmtl_ws_pending_holds;
static NSMutableDictionary<NSNumber *, NSMutableArray<NVMTLDeferredPublication *> *> *nvmtl_ws_deferred;
static NSObject *nvmtl_ws_lock(void) {
    static NSObject *lock; static dispatch_once_t once;
    dispatch_once(&once, ^{ lock = [NSObject new]; });
    return lock;
}
static void nvmtl_ws_defer(NVMTLCommandBuffer *owner, NVMTLTexture *t, BOOL dirtied, uint32_t sid) {
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_deferred) nvmtl_ws_deferred = [NSMutableDictionary new];
        NSMutableArray *waiting = nvmtl_ws_deferred[@(sid)];
        if (!waiting) nvmtl_ws_deferred[@(sid)] = waiting = [NSMutableArray new];
        // a texture written again keeps only its latest place in the order: published at its earlier place, a private
        // copy written between the two would be copied out after it and leave the older pixels current
        for (NSUInteger i = 0; i < waiting.count; i++) if (((NVMTLDeferredPublication *)waiting[i])->texture == t) { [waiting removeObjectAtIndex:i]; break; }
        NVMTLDeferredPublication *d = [NVMTLDeferredPublication new];
        d->texture = t; d->dirtied = dirtied; d->owner = owner;
        [waiting addObject:d];
    }
}
// One holder lets go of a surface. The last one releases the kernel mark and moves the textures waiting for it to settled.
static void nvmtl_ws_release(NVMTLSurfaceHolds *holds, uint32_t sid, NSMutableArray *settled) {
    NSNumber *n = @(sid);
    @synchronized (nvmtl_ws_lock()) {
        if (![holds->ids containsObject:n]) return;
        nvmtl_vk_fence_close(holds->fence, sid);
        [holds->ids removeObject:n];
        [nvmtl_ws_pending_holds removeObject:n];
        if ([nvmtl_ws_pending_holds countForObject:n]) return;
        nvmtl_ws_mark(sid, NO);
        NSArray *waiting = nvmtl_ws_deferred[n];
        if (waiting) { [settled addObjectsFromArray:waiting]; [nvmtl_ws_deferred removeObjectForKey:n]; }
    }
}
// Publishes what was waiting, after the marks are released. Returns NO when one of cb's own textures could not be
// published (its command buffer fails, as before); another command buffer's has already completed, so that is logged.
// The private planes of one two-plane surface are copied out together, at the place of the last of them
// (nvmtl_plane_group.h, nvmtl_surface_out_planes): one lock, one submission and one wait for the whole surface. Every
// plane is still copied out before this returns, so a command buffer held until publication (_scheduleAfterPublish)
// still reports scheduled only after the fence of the copy that holds its last pixels.
static BOOL nvmtl_ws_publish_settled(NSArray *settled, NVMTLCommandBuffer *cb) {
    BOOL ok = YES;
    const NSUInteger n = settled.count;
    int *role = NULL;
    if (n > 1 && nvmtl_surfout_planes_on()) {
        nvmtl_pg_item *it = calloc(n, sizeof *it); role = calloc(n, sizeof *role);
        for (NSUInteger i = 0; it && role && i < n; i++) {
            NVMTLDeferredPublication *d = settled[i];
            NVMTLTexture *r = d->texture->_parent ? d->texture->_parent : d->texture;
            it[i].surf = (uintptr_t)r->_surf; it[i].root = (uintptr_t)(__bridge void *)r; it[i].plane = (uint32_t)r->_plane;
            it[i].copy = r->_surf && !d->dirtied && !r->_vramOn;
            it[i].planes = it[i].copy ? (uint32_t)IOSurfaceGetPlaneCount(r->_surf) : 0;
        }
        if (!it || !role || !nvmtl_pg_plan(it, (int)n, role)) { free(role); role = NULL; }
        free(it);
    }
    for (NSUInteger i = 0; i < n; i++) {
        NVMTLDeferredPublication *d = settled[i];
        if (role && role[i] >= 0) continue;   // its plane is copied out by its group's lead, further on in this loop
        NSMutableArray<NVMTLDeferredPublication *> *members = [NSMutableArray arrayWithObject:d];
        int notOut = -1;   // a group's answer: the planes that were not copied out; -1 = every member on its own, as before
        if (role && role[i] == NVMTL_PG_LEAD) {
            NVMTLTexture *byPlane[NVMTL_PG_MAX_PLANES] = { nil };
            for (NSUInteger j = 0; j < i; j++) if (role[j] == (int)i) [members addObject:settled[j]];
            for (NVMTLDeferredPublication *m in members) { NVMTLTexture *r = m->texture->_parent ? m->texture->_parent : m->texture; byPlane[r->_plane] = r; }
            NSMutableArray<NVMTLTexture *> *roots = [NSMutableArray new];
            for (int p = 0; p < NVMTL_PG_MAX_PLANES; p++) if (byPlane[p]) [roots addObject:byPlane[p]];
            notOut = nvmtl_surface_out_planes(roots);
        }
        // each publication answers for its own plane only: a command buffer fails for a plane it wrote, not for another's
        for (NVMTLDeferredPublication *m in members) {
            NVMTLTexture *r = m->texture->_parent ? m->texture->_parent : m->texture;
            const BOOL done = notOut >= 0 ? !(notOut & (1 << r->_plane))
                                          : m->dirtied ? [m->texture nvmtlSurfaceOutDirtied:YES] : [m->texture nvmtlSurfaceOut];
            if (done) continue;
            if (cb && m->owner == cb) ok = NO;
            else nvlog("WindowServer surface %u: publication after its last write refused", (unsigned)IOSurfaceGetID(m->texture->_surf));
        }
    }
    free(role);
    return ok;
}
// The surfaces this command buffer writes and the last part that writes each: what the kernel fence holds
// (nvmtl_fence.h). The same walk as nvmtl_ws_mark_pending and nvmtl_busy_mark_commit.
static void nvmtl_fence_collect(NVMTLCommandBuffer *cb) {
    nvmtl_fence_hold_reset(&cb->_fence);
    for (NSUInteger i = 0; i < cb->_parts.count; i++) {
        NVMTLSubmissionPart *part = cb->_parts[i];
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) if (t->_surf) nvmtl_fence_hold_note(&cb->_fence, (uint32_t)IOSurfaceGetID(t->_surf), (uint32_t)t->_plane, (uint32_t)i);
    }
}
// Commit, OUTSIDE the command-buffer class lock and before the pending-write records are stamped: the surfaces this
// command buffer writes are marked pending in the kernel before commit returns, so WindowServer's swap that follows finds
// the marks; with the early ordering their shared VRAM is first marked newest.
// A normal IOSurfaceLock waits for GPU work still in flight on the surface (only kIOSurfaceLockAvoidSync skips that),
// and WindowServer relies on it: a window capture locks the surface it is still drawing (SkyLight's
// do_finish_and_clear_capture_state). The VRAM copy was marked newest only after the GPU finished, so a lock that came
// first found the system copy current and read zeros (black screenshots, blank Dock thumbnails, black lock screen).
// Marked here, the lock pages the surface off, and the page-off waits for the pending mark to clear.
// The VRAM mark takes the accelerator lock, which a page-off waiting for a pending surface holds until the completion
// thread releases that surface. So it runs outside the class lock (the completion thread takes that one between command
// buffers), and before this command buffer's own pending marks: with those in first, a page-off of a surface this
// command buffer writes would wait for it, and it cannot complete while its commit waits here. Either way only the
// kernel's 100 ms bound would end the wait, and the page-off would then copy unfinished pixels.
// The VRAM mark moves the IOSurface seed, so the pending-write records are stamped after it
// (nvmtl_surface_register_writes): a record stamped before the move matched nothing, every frame's read of the surface
// still in flight took the CPU path (page-off, wait, 8 MB upload) on the compositor's thread, and a 144 Hz desktop ran
// at 90 frames a second.
static void nvmtl_ws_mark_pending(NVMTLCommandBuffer *cb) {
    if (!nvmtl_ws_kernel_waits()) return;
    NSMutableSet *ids = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) if (t->_surf) {
            if (!ids) ids = [NSMutableSet new];
            [ids addObject:@(IOSurfaceGetID(t->_surf))];
        }
    }
    if (!ids) return;
    NVMTLSurfaceHolds *holds = [NVMTLSurfaceHolds new];
    holds->ids = ids; holds->early = nvmtl_ws_surface_wait();
    if (holds->early) {
        // One kernel mark per surface plane per commit. A surface that several parts of this command buffer write, or
        // that several textures (views, planes' wrappers) share, was marked once for each of them, back to back with no
        // GPU or CPU work between: each mark is an ioctl that takes the accelerator lock, and WindowServer pays them on
        // every composite. The first mark's answer stands for the rest of this loop.
        NSMutableSet *dirtied = [NSMutableSet new];
        NSMutableDictionary<NSNumber *, NSNumber *> *marked = [NSMutableDictionary new];
        for (NVMTLSubmissionPart *part in cb->_parts) {
            if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *t in part->surfaces) {
                // a tiled image reaches the VRAM only by its copy at publication, so its VRAM is not marked newest here
                if (!t->_surf || !t->_vramOn || t->_surfaceLinear.img) continue;
                const uint32_t sid = (uint32_t)IOSurfaceGetID(t->_surf), plane = (uint32_t)t->_plane;
                NSNumber *key = @(((uint64_t)sid << 8) | (plane & 0xffu)), *done = marked[key];
                if (!done) { done = @(nvmtl_vk_surface_dirty(sid, plane)); marked[key] = done; }
                if (!done.intValue) [dirtied addObject:t];
            }
        }
        holds->dirtied = dirtied;
    }
    // the kernel fence's holds, after the VRAM marks and before the pending marks, which leave it the surfaces it took
    nvmtl_fence_collect(cb);
    nvmtl_vk_fence_open(&cb->_fence, NVMTL_FENCE_F_COMPOSITOR | (holds->early ? NVMTL_FENCE_F_AUTO : 0));
    holds->fence = cb->_fence.cookie;
    @synchronized (nvmtl_ws_lock()) {
        if (!nvmtl_ws_pending_holds) nvmtl_ws_pending_holds = [NSCountedSet new];
        for (NSNumber *n in ids) { [nvmtl_ws_pending_holds addObject:n]; nvmtl_ws_mark(n.unsignedIntValue, YES); }
    }
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, holds, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
}
// The GPU has finished part index of cb. Without the early ordering, returns every texture of the part for nvmtlSurfaceOut
// and keeps the marks until the end of the command buffer (nvmtl_ws_mark_ready), as before. With it, returns nothing:
// this command buffer's mark on a surface is released after the last of its parts that writes the surface, and settled
// receives what the releases freed, to be published after them (a CPU lock waiting in the page-off for a mark holds the
// surface's lock, which publication takes). Released earlier, the swap or a capture would read the surface with a later
// part's write still in flight.
static NSArray *nvmtl_ws_part_landed(NVMTLCommandBuffer *cb, NSUInteger index, NSMutableArray *settled) {
    NVMTLSubmissionPart *part = cb->_parts[index];
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    NSMutableArray *publish = [NSMutableArray new];
    if (!holds || !holds->early) { for (NVMTLTexture *t in part->surfaces) [publish addObject:t]; return publish; }
    NSMutableArray *last = [NSMutableArray new];
    for (NVMTLTexture *t in part->surfaces) {
        if (!t->_surf) { [publish addObject:t]; continue; }
        const uint32_t sid = (uint32_t)IOSurfaceGetID(t->_surf);
        // deferred before the release below, so the release that turns out to be the last one publishes it
        nvmtl_ws_defer(cb, t, [holds->dirtied containsObject:t], sid);
        BOOL later = NO;
        for (NSUInteger i = index + 1; i < cb->_parts.count && !later; i++) {
            NVMTLSubmissionPart *next = cb->_parts[i];
            if (![next isKindOfClass:[NVMTLSubmissionPart class]]) continue;
            for (NVMTLTexture *other in next->surfaces) if (other->_surf && (uint32_t)IOSurfaceGetID(other->_surf) == sid) { later = YES; break; }
        }
        if (!later) [last addObject:@(sid)];
    }
    for (NSNumber *n in last) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    return publish;
}
// The command buffer has finished (or failed): every hold it still has is released, and what was waiting is published.
static void nvmtl_ws_mark_ready(NVMTLCommandBuffer *cb) {
    NVMTLSurfaceHolds *holds = objc_getAssociatedObject(cb, nvmtl_ws_marks_key);
    if (!holds) return;
    NSArray *ids; @synchronized (nvmtl_ws_lock()) { ids = holds->ids.allObjects; }
    NSMutableArray *settled = [NSMutableArray new];
    for (NSNumber *n in ids) nvmtl_ws_release(holds, n.unsignedIntValue, settled);
    objc_setAssociatedObject(cb, nvmtl_ws_marks_key, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    (void)nvmtl_ws_publish_settled(settled, nil);
}
static void nvmtl_surface_finish_writes(NVMTLCommandBuffer *cb) {
    nvmtl_ws_mark_ready(cb);
    @synchronized ([NVMTLCommandBuffer class]) {
        NSMutableDictionary *writes = [nvmtl_surface_writers objectForKey:cb->_queue];
        for (id key in [writes.allKeys copy]) {
            NVMTLPendingSurfaceWrite *write = writes[key];
            if (!write->buffer || write->buffer == cb) [writes removeObjectForKey:key];
        }
        if (!writes.count) [nvmtl_surface_writers removeObjectForKey:cb->_queue];
    }
}

static NSMutableDictionary *nvmtl_busy_latest;
static _Atomic uint64_t nvmtl_busy_seq;
static NSObject *nvmtl_busy_lock(void) { static NSObject *l; static dispatch_once_t once; dispatch_once(&once, ^{ l = [NSObject new]; }); return l; }
static BOOL nvmtl_busy_marks_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SURFACE_BUSY"), *me = getprogname();
        on = !(e && e[0] == '0') && !(me && !strcmp(me, "WindowServer")); }
    return on;
}
static void nvmtl_busy_mark_commit(NVMTLCommandBuffer *cb) {
    if (!nvmtl_busy_marks_on()) return;
    // the kernel fence's holds first, then the tags, which say which of their writes the kernel holds
    nvmtl_fence_collect(cb);
    nvmtl_vk_fence_open(&cb->_fence, 0);
    NSMutableDictionary *marks = nil;
    for (NVMTLSubmissionPart *part in cb->_parts) {
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        for (NVMTLTexture *t in part->surfaces) {
            if (!t->_surf) continue;
            NSString *key = nvmtl_surface_writer_key(t);
            if (marks[key]) continue;
            if (!marks) marks = [NSMutableDictionary new];
            const uint64_t seq = atomic_fetch_add(&nvmtl_busy_seq, 1) + 1;
            marks[key] = @[t, @(seq)];
            @synchronized (nvmtl_busy_lock()) {
                if (!nvmtl_busy_latest) nvmtl_busy_latest = [NSMutableDictionary new];
                nvmtl_busy_latest[key] = @(seq);
                nvmtl_busy_write(t->_surf, t->_plane, seq, 0);
            }
        }
    }
    cb->_busyMarks = marks;
}
// The done tags go out before the holds close, and nothing returns before the close. WAS: close first, then the tags: a
// reader that read the tag in between found it pending with no hold behind it, the kernel answered NONE at once, and the
// reader polled the tag (one 100 us step, up to 10 ms when a newer write of that plane came in meanwhile). Both say what
// is already true when this runs: every part has landed and been published, or the command buffer failed. A reader that
// finds the tag done reads; one already asleep on the hold wakes at the close just after.
static void nvmtl_busy_mark_done(NVMTLCommandBuffer *cb) {
    NSDictionary *marks = cb->_busyMarks;
    cb->_busyMarks = nil;
    for (NSString *key in marks) {
        NSArray *m = marks[key]; NVMTLTexture *t = m[0]; const uint64_t seq = [m[1] unsignedLongLongValue];
        @synchronized (nvmtl_busy_lock()) {
            if ([nvmtl_busy_latest[key] unsignedLongLongValue] != seq) continue;
            [nvmtl_busy_latest removeObjectForKey:key];
            nvmtl_busy_write(t->_surf, t->_plane, seq, 1);
        }
    }
    nvmtl_vk_fence_close_all(&cb->_fence);   // every command buffer, every process, also after an error
}
// NVMTL_BUSY_DONE_EARLY=0: a command buffer that completed writes its done tags and closes its holds at the end of
// nvmtlFinishExecution, after its scheduled report and its presentations, as before (nvmtlFinishExecution says why
// they now go first). Read once.
static BOOL nvmtl_busy_done_early_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_BUSY_DONE_EARLY"); on = nvmtl_busy_marks_on() && !(e && e[0] == '0');
        nvlog("surface busy tags: done %s (NVMTL_BUSY_DONE_EARLY=%s)", on ? "before scheduled and present" : "at the end of the command buffer", e ? e : "unset"); }
    return on;
}

@implementation NVMTLSubmissionPart
- (void)dealloc {
    if (inflight) {
        nvlog("commit: G-SUB BUG - a part submitted ahead reached dealloc unfinished; finishing it now");
        if (nvmtl_gsub_finish(self) != 0) {
            (void)CFBridgingRetain(resources); (void)CFBridgingRetain(surfaces); (void)CFBridgingRetain(scratch);
            memset(&commands, 0, sizeof commands);
            return;
        }
    }
    if (commands.cb) nvmtl_vk_cmd_abandon(&commands);
}
@end

static NSMutableArray<NVMTLCommandBuffer *> *nvmtl_pending_buffers;
static BOOL nvmtl_pumping;
static void nvmtl_pump_buffers(void);
static BOOL nvmtl_async_commit_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_ASYNC_COMMIT"); on = !(e && e[0] == '0');
        nvlog("commit: %s (NVMTL_ASYNC_COMMIT=%s)", on ? "ASYNC (default) - execution worker, submit ahead, queue capacity enforced" : "synchronous (NVMTL_ASYNC_COMMIT=0)", e ? e : "unset"); }
    return on;
}
// NVMTL_CB_LEAN=0: every command buffer makes its two handler dispatch groups up front, and every -commandBuffer takes
// the command-queue class lock to find the queue's capacity semaphore, as in 3.0.5. Otherwise a group is made when the
// first handler of its kind is dispatched and the semaphore is made with the queue (nvmtl_cb_lean.h). Read once.
static BOOL nvmtl_cb_lean_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_CB_LEAN"); on = nvmtl_cb_lean_env_on(e);
        nvlog("commit: command buffer %s (NVMTL_CB_LEAN=%s)",
              on ? "handler groups made on first use, queue capacity made with the queue" : "handler groups and queue capacity made as in 3.0.5",
              e ? e : "unset"); }
    return on;
}
static _Atomic unsigned long long gSkipEmpty;
static int nvmtl_skip_empty_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SKIP_EMPTY"); on = !(e && e[0] == '0');
        nvlog("commit: empty submission parts %s (NVMTL_SKIP_EMPTY=%s)", on ? "are NOT submitted" : "are submitted as before b78", e ? e : "unset"); }
    return on;
}

// The rest of pull request 524 of the original project that touches submission, adapted; each is read once.
// NVMTL_GSUB_HOST_READS=0: a part with any caller copy (a newBufferWithBytesNoCopy buffer the driver copies) waits for
// the worker, as in 3.0.4. Otherwise one whose caller copies are all buffers it only reads, and that no sealed part may
// have written, can be submitted ahead (nvmtl_prepare_submission_copies).
static BOOL nvmtl_gsub_host_reads_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_GSUB_HOST_READS"); on = !(e && e[0] == '0');
        nvlog("commit: a part that only reads caller copies no part has written %s (NVMTL_GSUB_HOST_READS=%s)",
              on ? "can be submitted ahead" : "waits for the worker", e ? e : "unset"); }
    return on;
}
// NVMTL_SCHEDULED_AFTER_SUBMIT=0: "scheduled" is reported before a part is handed to the queue, as in 3.0.4. Otherwise
// once the queue has accepted it and its kernel fence is armed (nvmtlSubmitAhead, nvmtlAdvancePart).
static BOOL nvmtl_scheduled_after_submit_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SCHEDULED_AFTER_SUBMIT"); on = !(e && e[0] == '0');
        nvlog("commit: scheduled is reported %s (NVMTL_SCHEDULED_AFTER_SUBMIT=%s)",
              on ? "once the queue has accepted the part" : "before the part is handed to the queue", e ? e : "unset"); }
    return on;
}
// NVMTL_SCHEDULE_EARLY=0: a command buffer held until its surface writes are published reports "scheduled" only when it
// has finished, as in 3.0.4. Otherwise as soon as the held writes are (nvmtlScheduledAfterPublished).
static BOOL nvmtl_schedule_early_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_SCHEDULE_EARLY"); on = !(e && e[0] == '0');
        nvlog("commit: a command buffer held until its surface writes are published reports scheduled %s (NVMTL_SCHEDULE_EARLY=%s)",
              on ? "once the parts that hold it have published them" : "when it has finished", e ? e : "unset"); }
    return on;
}

// A caller copy that a part being sealed may write holds every later part that reads it from the submit-ahead, for good:
// the copy in of that part's submission could land under this part's write, and this part's copy back would then take
// the reader's bytes for the GPU's (nvmtl_prepare_submission_copies). Marked at the seal, before the commit that lets
// anything submit the part. A buffer reached through a texture or a heap is not a member: its readers always hold.
static void nvmtl_note_host_writes(NVMTLResSet *members) {
    if (!nvmtl_gsub_host_reads_on()) return;
    for (id o in members) {
        if (![o isKindOfClass:[NVMTLBuffer class]]) continue;
        NVMTLBuffer *b = o;
        if (b->_hostPtr && [members isWrittenObject:b]) __atomic_store_n(&b->_gpuWritten, YES, __ATOMIC_RELEASE);
    }
}

@implementation NVMTLCommandBuffer (EventSubmission)
- (void)nvmtlReserveQueue {
    if (_reservation) return;
    NVMTLQueueReservation *r = [NVMTLQueueReservation new]; r->buffer = self;
    _reservation = r;
    if (!_queue->_reservations) _queue->_reservations = [NSMutableArray new];
    [_queue->_reservations addObject:r];
}
- (void)nvmtlReleaseReservation {
    if (_reservation) [_queue->_reservations removeObjectIdenticalTo:_reservation];
    _reservation = nil;
}
- (void)nvmtlSealPartWithSignal:(id)event value:(uint64_t)value restart:(BOOL)restart {
    if (!_parts) _parts = [NSMutableArray new];
    nvmtl_g79_flush(self);
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->commands = _c;
    memset(&_c, 0, sizeof(_c));
    part->resources = [(NVMTLResSet *)_resources nvmtlTakeAll]; part->surfaces = [_surfDirty copy];
    nvmtl_note_host_writes((NVMTLResSet *)part->resources);
    // Another process may read an IOSurface once its writer is scheduled, and nothing orders its queue after ours.
    // A surface whose VRAM is shared is covered by the kernel (a CPU lock's page-off waits for the pending write); one we
    // write through a private image is copied out only after the GPU has finished, and a CPU lock does not wait for that.
    // WindowServer hands ScreenCaptureKit clients their frame once its command buffer is scheduled (Apple's IOSurfaceLock
    // waits for the GPU): a capture client (Parsec's encoder, a screen recorder) read the two-plane NV12 capture surface
    // before the copy-out, so it got the surface's previous frame, and now and then the new one when the copy-out won the
    // race: frames out of order. Such a command buffer reports "scheduled" once its writes are published.
    // Chromium, Chrome and Edge hand their layers to another process from the scheduled callback, and shared family VRAM gives
    // that process no queue dependency on ours: reporting scheduled before the write is published flickered whole pages
    // there. Those processes default to 1, and so do the iOS Simulator's (NVMTL_SCHEDULE_SIMULATOR=0 keeps those on 3);
    // all others to 3.
    // NVMTL_SCHEDULE_AFTER_SURFACE_WRITES=3 does it only for two-plane surfaces written through private images (the
    // NV12 surfaces WindowServer draws captured frames into, so it costs nothing without capture), =2 for every private one,
    // =1 for every surface write, =0 for none.
    static int after = -1;
    if (after < 0) after = nvmtl_schedule_after_mode_sim(getenv("NVMTL_SCHEDULE_AFTER_SURFACE_WRITES"), getprogname(),
                                                          getenv("NVMTL_SCHEDULE_SIMULATOR"));
    NVMTLTexture *drawable = _present ? (_present->_parent ?: _present) : nil;
    BOOL holds = NO;
    for (NVMTLTexture *s in part->surfaces) {
        if (s == drawable || !after) continue;
        NVMTLTexture *r = s->_parent ? s->_parent : s;
        const unsigned long planes = r->_surf ? (unsigned long)IOSurfaceGetPlaneCount(r->_surf) : 0;
        // a tiled image of a Managed wrapper is published by a copy after the GPU finished, as a private image is
        const BOOL direct = r->_vramOn && !r->_surfaceLinear.img;
        const int waits = direct && planes > 1 && nvmtl_ws_kernel_waits() && nvmtl_ws_surface_wait();
        if (nvmtl_schedule_after_surface(after, r->_surf != NULL, direct, planes, waits)) holds = YES;
    }
    // The part remembers it (nvmtlScheduledAfterPublished asks the later parts), and the hold is set under the lock
    // nvmtlMarkScheduled reads it under.
    part->holdsSchedule = holds;
    if (holds) { [_completionCondition lock]; _scheduleAfterPublish = YES; [_completionCondition unlock]; }
    part->scratch = [_scratch copy]; part->signalEvent = event; part->value = value;
    part->encoders = _nEnc - _nEncSealed; _nEncSealed = _nEnc;
    if (_g79Sig.count) { part->signals = [_g79Sig copy]; [_g79Sig removeAllObjects]; }
    [_parts addObject:part];
    [_surfDirty removeAllObjects]; [_scratch removeAllObjects];
    // The repeated-setBytes cache points at ring chunks without owning them; the part now owns those chunks and frees
    // them when it completes, which can happen while this command buffer is still being encoded. A cache entry that
    // outlived its chunk was bound and retained again by the next identical setBytes, and the compute encoder's binding
    // table later released a freed object (mediaanalysisd under MPS convolution, endEncoding / .cxx_destruct).
    memset(_g79BRing, 0, sizeof _g79BRing); memset(_g79BLen, 0, sizeof _g79BLen);
    // Recording goes on after this seal, and the encoders' binding tables still name these resources by raw Vulkan
    // handle: a later dispatch snapshots them again without rebinding. The command buffer keeps holding them until it
    // completes, as Metal's do. WAS: only the part held them, so a texture the app had released died when that part
    // completed and the next dispatch wrote its destroyed image view (NVK abort in get_sampled_image_view_desc under
    // nvk_UpdateDescriptorSets: mediaanalysisd, Safari, wallpapers).
    if (restart) {
        NVMTLResSet *previous = (NVMTLResSet *)part->resources, *next = (NVMTLResSet *)_resources;
        for (id o in previous) {
            if ([previous isWrittenObject:o]) [next addObject:o]; else [next addReadOnlyObject:o];
        }
    }
    if (restart && nvmtl_vk_cmd_begin(&_queue->_q, &_c)) {
        _cbError = [NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorOutOfMemory
            userInfo:@{NSLocalizedDescriptionKey:@"Could not allocate recording after event boundary"}];
    }
}
- (void)nvmtlRecordWait:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        BOOL self_ = NO;
        for (NSArray *p in _g79Promised) if (p[0] == event && [p[1] unsignedLongLongValue] >= value) { self_ = YES; break; }
        BOOL held = !self_ && [event respondsToSelector:@selector(signaledValue)]
            && ((uint64_t(*)(id,SEL))objc_msgSend)(event, @selector(signaledValue)) >= value;
        if (self_ || held) {
            if (_g79C2C && nvmtl_g79_on(NVMTL_G79_WFOLD)) { _g79Owed = YES; nvmtl_g79_count(G79C_WAITFOLD); }
            else if (_c.cb) { nvmtl_vk_cmd_barrier(&_c); _g79Owed = NO; _g79C2C = NO; }
            nvmtl_g79_count(self_ ? G79C_WAITSELF : G79C_WAITHELD);
            return;
        }
        nvmtl_g79_count(G79C_WAITSPLIT);
    }
    [self nvmtlSealPartWithSignal:nil value:0 restart:YES];
    NVMTLSubmissionPart *part = [NVMTLSubmissionPart new];
    part->waitEvent = event; part->value = value; [_parts addObject:part];
}
- (void)nvmtlRecordSignal:(id)event value:(uint64_t)value {
    if (!event || _committed) return;
    if (nvmtl_g79_on(NVMTL_G79_EV)) {
        if (!_g79Sig) _g79Sig = [NSMutableArray new];
        if (!_g79Promised) _g79Promised = [NSMutableArray new];
        [_g79Sig addObject:@[event, @(value)]]; [_g79Promised addObject:@[event, @(value)]];
        nvmtl_g79_count(G79C_SIGRIDE);
        return;
    }
    [self nvmtlSealPartWithSignal:event value:value restart:YES];
}
- (void)nvmtlDispatchHandlers:(NSArray *)handlers scheduled:(BOOL)scheduled {
    if (!handlers.count) return;
    dispatch_queue_t order;
    dispatch_queue_t target;
    // the class, not the queue: apps may hold @synchronized(queue) while they wait for this command buffer
    @synchronized ([NVMTLCommandQueue class]) {
        if (!_queue->_callbackOrderQueue)
            _queue->_callbackOrderQueue = dispatch_queue_create("com.nvmtl.command-callbacks", DISPATCH_QUEUE_SERIAL);
        order = _queue->_callbackOrderQueue;
        target = _queue->_completionQueue ?: dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
    }
    // Both callers hold _completionCondition, which is also where the waiters read the groups (nvmtl_cb_lean.h).
    if (nvmtl_cb_group_make_now(_callbackGroup != nil, handlers.count)) _callbackGroup = dispatch_group_create();
    if (scheduled && nvmtl_cb_group_make_now(_scheduledGroup != nil, handlers.count)) _scheduledGroup = dispatch_group_create();
    for (NSUInteger i = 0; i < handlers.count; ++i) {
        dispatch_group_enter(_callbackGroup);
        if (scheduled) dispatch_group_enter(_scheduledGroup);
    }
    dispatch_async(order, ^{
        dispatch_sync(target, ^{
            for (MTLCommandBufferHandler handler in handlers) {
                handler(self);
                if (scheduled) dispatch_group_leave(self->_scheduledGroup);
                dispatch_group_leave(self->_callbackGroup);
            }
        });
    });
}
// The hold (_scheduleAfterPublish) is read under the lock its writers take: the submit-ahead pass calls this on its own
// thread while the worker can release the hold (nvmtlScheduledAfterPublished). WAS: read before the lock. From pull
// request 524 of the original project (P5).
- (void)nvmtlMarkScheduled {
    [_completionCondition lock];
    if (!_scheduleAfterPublish && !_wasScheduled) {
        _wasScheduled = YES; _cbstatus = MTLCommandBufferStatusScheduled;
        NSArray *handlers = [_scheduledHandlers copy]; [_scheduledHandlers removeAllObjects];
        [self nvmtlDispatchHandlers:handlers scheduled:YES];
        [_completionCondition broadcast];
    }
    [_completionCondition unlock];
}
// Releases the hold, under the lock nvmtlMarkScheduled reads it under; YES when there was one.
- (BOOL)nvmtlReleaseScheduleHold {
    [_completionCondition lock]; const BOOL held = _scheduleAfterPublish; _scheduleAfterPublish = NO; [_completionCondition unlock];
    return held;
}
// The part at _nextPart has landed and its surface writes have been published (nvmtlAdvancePart). A command buffer
// held until its surface writes are published reports "scheduled" only when it has finished. A later part of it can
// wait for an event that only a command buffer committed from its scheduled handler signals (the iOS Simulator's
// processes do this): held to the end, that wait has nothing to end it, and the command buffer never finishes. So when
// a later part waits for an event, the report is made here, once no later part writes a surface that holds it. Where
// WindowServer's surfaces are published only when their last holder lets go (nvmtl_ws_part_landed), the hold stays
// while a texture of this command buffer still waits for another holder (nvmtl_ws_deferred), and while a later part
// writes any surface: it may be what this part's publication waits for. With no event wait later, the report stays at
// the end, as before (a reader handed a surface from the scheduled handler would otherwise find its busy tag still
// pending). Adapted from pull request 524 of the original project (P5), which reported early whatever the later parts
// were, as long as none held. NVMTL_SCHEDULE_EARLY=0: held to the end, as in 3.0.4.
- (void)nvmtlScheduledAfterPublished {
    if (!nvmtl_schedule_early_on()) return;
    [_completionCondition lock]; const BOOL held = _scheduleAfterPublish; [_completionCondition unlock];
    if (!held) return;
    NVMTLSurfaceHolds *ws = objc_getAssociatedObject(self, nvmtl_ws_marks_key);
    const BOOL deferring = ws && ws->early;
    BOOL waits = NO;
    for (NSUInteger i = _nextPart + 1; i < _parts.count; i++) {
        NVMTLSubmissionPart *next = _parts[i];
        if (![next isKindOfClass:[NVMTLSubmissionPart class]]) continue;
        if (next->holdsSchedule || (deferring && next->surfaces.count)) return;
        if (next->waitEvent) waits = YES;
    }
    if (!waits) return;
    if (deferring) @synchronized (nvmtl_ws_lock()) {
        for (NSArray<NVMTLDeferredPublication *> *waiting in nvmtl_ws_deferred.objectEnumerator)
            for (NVMTLDeferredPublication *d in waiting) if (d->owner == self) return;
    }
    if ([self nvmtlReleaseScheduleHold]) [self nvmtlMarkScheduled];
}
- (void)nvmtlCollectDeviceTiming:(nvk_cmdbuf *)commands {
    if (!commands->timing.valid) { _gpuTimingInvalid = YES; return; }
    if (!_gpuTimingSeen) { _gpuTiming = commands->timing; _gpuTimingSeen = YES; }
    else {
        _gpuTiming.end_tick = commands->timing.end_tick;
        _gpuTiming.host_after_ns = commands->timing.host_after_ns;
    }
}
- (void)nvmtlFinishExecution:(NSError *)error {
    // The ahead pass can run on another thread (nvmtl_ahead_kick). Close the parts to it first, so it cannot submit a
    // part this loop has already passed: that part's fence and its in-flight slot would never come back.
    @synchronized ([NVMTLCommandBuffer class]) { _partsRetiring = YES; }
    // Completed: every part has landed and been published (nvmtlAdvancePart), so the done tags and the holds go out
    // before anyone is handed a surface, by the scheduled report held back until here or by a presentation. WAS: at the
    // end, after both: WindowServer compositing a drawable just presented, or a Chromium layer handed over from its
    // scheduled callback, found the tag pending and slept in the kernel until this thread got there, behind the
    // command-buffer class lock that the submit-ahead pass holds across its submissions. Not after an error (parts
    // submitted ahead can still be running, the loop below waits for them) and not in WindowServer, which writes no tags
    // and whose holds close after its publications in nvmtl_surface_finish_writes: both keep the call at the end.
    if (!error && nvmtl_busy_done_early_on()) nvmtl_busy_mark_done(self);
    if ([self nvmtlReleaseScheduleHold]) [self nvmtlMarkScheduled];
    for (NSUInteger i = _nextPart; i < _parts.count; i++) {
        NVMTLSubmissionPart *p = _parts[i];
        if (![p isKindOfClass:[NVMTLSubmissionPart class]] || !p->inflight) continue;
        int result = nvmtl_gsub_finish(p);
        if (!result) [self nvmtlCollectDeviceTiming:&p->commands];
        else _gpuTimingInvalid = YES;
        if (result == -2) {
            if (!nvmtl_quarantined_parts) nvmtl_quarantined_parts = [NSMutableArray new];
            [nvmtl_quarantined_parts addObject:p];
        }
    }
    if (!error && _presentations.count) {
        // Present on a serial queue of its own, in order, not on the execution queue: -[CAMetalDrawable present] takes the
        // layer's lock, which -[CAMetalLayer nextDrawable] holds on the app's thread, and a hook inside nextDrawable (the
        // Metal HUD creating its font texture) waits for a command buffer queued behind this one. WAS: inline here, a
        // deadlock (No Man's Sky with MetalForceHudEnabled: white window, main thread in waitUntilCompleted, the execution
        // queue in present). NVMTL_PRESENT_INLINE=1: the old inline presents.
        if (_present) nvmtl_present_dump(_present->_parent ?: _present);   // the finished drawable, before it is handed over
        static dispatch_queue_t presentQ; static int inl = -1; static dispatch_once_t once;
        dispatch_once(&once, ^{
            const char *e = getenv("NVMTL_PRESENT_INLINE"); inl = e && *e && *e != '0';
            presentQ = dispatch_queue_create("nvmtl.present", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
        });
        if (inl) { for (dispatch_block_t action in _presentations) action(); }
        else { NSArray *actions = [_presentations copy]; dispatch_async(presentQ, ^{ for (dispatch_block_t action in actions) action(); }); }
    }
    [_presentations removeAllObjects]; _present = nil;
    double deviceStart = 0, deviceEnd = 0;
    if (!error && _gpuTimingSeen && !_gpuTimingInvalid)
        (void)nvmtl_vk_interval_seconds(&_gpuTiming, &deviceStart, &deviceEnd);
    nvmtl_surface_finish_writes(self);
    nvmtl_busy_mark_done(self);   // after an error, in WindowServer, or with NVMTL_BUSY_DONE_EARLY=0; otherwise nothing is left
    [_completionCondition lock];
    _gpuStart = deviceStart; _gpuEnd = deviceEnd;
    _legacyKernelEnd = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    _cbError = error; _cbstatus = error ? MTLCommandBufferStatusError : MTLCommandBufferStatusCompleted;
    _executionDone = YES;
    [_completionCondition unlock];
    @synchronized ([NVMTLCommandBuffer class]) { [_parts removeAllObjects]; }
    // A finished command buffer lets go of everything only its GPU work needed: the setBytes ring and the scratch
    // buffers it filled, and any resources still listed on it. Apple's command buffers do the same. An app's
    // autorelease pool can keep thousands of finished command buffers alive during a long loop (Geekbench 7 does),
    // and holding these until the command buffer itself died filled VRAM until allocations were refused.
    [_scratch removeAllObjects]; _e78Ring = nil; _e78RingOff = 0; memset(_g79BRing, 0, sizeof _g79BRing);
    [(NVMTLResSet *)_resources removeAllObjects]; [_stTwins removeAllObjects];
    // Applications may retain completed command buffers. Pending overwrite
    // bookkeeping must not keep their IOSurfaces and VRAM alive indefinitely.
    [_surfOverwrites removeAllObjects]; _surfOverwrites = nil;
    if (!error) nvmtl_res2_cb_done(self);
    [self nvmtlReleaseCapacity];
}
- (void)nvmtlFinishCallbacks {
    if (nvmtl_cbt_on() && _cbtSeq)
        // C seq create commit firstSubmit gpuStart gpuEnd fenceSeen done nDispatch firstKernel (ns, CLOCK_UPTIME_RAW)
        nvmtl_cbt_line("C %llu %llu %llu %llu %llu %llu %llu %llu %u %s\n", (unsigned long long)_cbtSeq,
            (unsigned long long)_cbtCreate, (unsigned long long)_cbtCommit, (unsigned long long)(_legacyKernelStart * 1e9),
            (unsigned long long)(_gpuStart * 1e9), (unsigned long long)(_gpuEnd * 1e9),
            (unsigned long long)(_gpuTimingSeen ? _gpuTiming.host_after_ns : 0), (unsigned long long)nvmtl_cbt_now(),
            _cbtND, _cbtK[0] ? _cbtK : "-");
    [_completionCondition lock];
    NSArray *handlers = [_handlers copy]; [_handlers removeAllObjects];
    [self nvmtlDispatchHandlers:handlers scheduled:NO];
    _completionReady = YES;
    [_completionCondition broadcast]; [_completionCondition unlock];
}
static unsigned nvmtl_gsub_cap(void) {
    static int cap = -1;
    if (cap < 0) { const char *e = getenv("NVMTL_GSUB_INFLIGHT"); int v = e ? atoi(e) : 16;
        cap = v < 1 ? 1 : v > 32 ? 32 : v;
        nvlog("commit: G-SUB submit-ahead %s, at most %d parts in flight (NVMTL_GSUB_INFLIGHT=%s)",
              nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) ? "ON" : "off", cap, e ? e : "unset"); }
    return (unsigned)cap;
}
static BOOL nvmtl_gsub_ahead_on(void) { return nvmtl_async_commit_on() && nvmtl_g79_on(NVMTL_G79_SUB) && nvmtl_gsub_cap(); }
static NSMapTable *nvmtl_evfold_submitted;
static _Atomic unsigned long long gEvFold, gEvFoldEmpty;
static BOOL nvmtl_evfold_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_EVFOLD"); on = !(e && e[0] == '0');
        nvlog("commit: sub1 EVFOLD %s - an event wait whose signal is already in the channel %s (NVMTL_EVFOLD=%s)",
              on ? "ON" : "off", on ? "is ordered by the channel, no CPU hold" : "is held until the CPU reads the signal", e ? e : "unset"); }
    return on;
}
static uint64_t nvmtl_evfold_promised(id event) {
    return event ? [[nvmtl_evfold_submitted objectForKey:event] unsignedLongLongValue] : 0;
}
static void nvmtl_evfold_promise(id event, uint64_t value) {
    if (!event || !nvmtl_evfold_on()) return;
    if (!nvmtl_evfold_submitted) nvmtl_evfold_submitted = [NSMapTable weakToStrongObjectsMapTable];
    if (value > nvmtl_evfold_promised(event)) [nvmtl_evfold_submitted setObject:@(value) forKey:event];
}
static void nvmtl_evfold_promise_part(NVMTLSubmissionPart *part) {
    if (part->signalEvent) nvmtl_evfold_promise(part->signalEvent, part->value);
    for (NSArray *s in part->signals) nvmtl_evfold_promise(s[0], [s[1] unsignedLongLongValue]);
}
static void nvmtl_evfold_census(_Atomic unsigned long long *c, const char *what) {
    const unsigned long long k = atomic_fetch_add(c, 1) + 1;
    if (!(k & (k - 1))) nvlog("commit: sub1 EVFOLD %llu %s", k, what);
}
static void nvmtl_gsub_census(void) {
    const unsigned long long k = atomic_load(&gsub_ahead);
    if (k & (k - 1)) return;
    uint64_t s[9]; nvmtl_vk_gsub_nvk_stats(s, 9);
    nvlog("commit: G-SUB %llu parts submitted ahead, peak %llu in flight | NVK %s submits %llu acquires %llu cpuwaits %llu slotwaits %llu fifowaits %llu deferred %llu reaped %llu waits %llu",
          k, (unsigned long long)atomic_load(&gsub_peak), s[0] == ~0ull ? "G-SUB ABSENT" : s[0] ? "async" : "SYNC (NVRM_ASYNC=0)",
          (unsigned long long)s[1], (unsigned long long)s[2], (unsigned long long)s[3], (unsigned long long)s[4],
          (unsigned long long)s[5], (unsigned long long)s[6], (unsigned long long)s[7], (unsigned long long)s[8]);
}
// A texture over a copy-backed buffer must refresh the same bytes as a direct
// buffer binding. Keep direct managed-buffer writeback and copy each backing once.
static NSArray<NVMTLBuffer *> *nvmtl_submission_copies(NSSet *resources, BOOL writtenOnly) {
    NVMTLResSet *known = [resources isKindOfClass:[NVMTLResSet class]] ? (NVMTLResSet *)resources : nil;
    NSMutableSet<NVMTLBuffer *> *copies = nil;
    for (id resource in resources) {
        if ([resource isKindOfClass:[NVMTLHeapPin class]]) {   // a used heap: its members with a host copy
            NVMTLHeapPin *pin = resource;
            NSArray *nested = nvmtl_submission_copies([NSSet setWithArray:[pin allCopyCandidates]], writtenOnly);
            if (nested.count) { if (!copies) copies = [NSMutableSet new]; [copies addObjectsFromArray:nested]; }
            continue;
        }
        NVMTLBuffer *buffer = nil;
        if ([resource isKindOfClass:[NVMTLBuffer class]]) {
            NVMTLBuffer *candidate = resource;
            // Managed shadows and texture aliases retain their existing synchronization rules.
            if (writtenOnly && candidate->_hostPtr && !candidate->_shadow.map && !candidate->_texSeen && known && ![known isWrittenObject:candidate]) continue;
            buffer = candidate;
        }
        else if ([resource isKindOfClass:[NVMTLTexture class]]) {
            NVMTLTexture *texture = resource;
            if (writtenOnly && texture->_usage != MTLTextureUsageUnknown &&
                !(texture->_usage & (MTLTextureUsageShaderWrite | MTLTextureUsageRenderTarget))) continue;
            buffer = texture->_backBuf ?: (texture->_parent ? texture->_parent->_backBuf : nil);
        }
        if (!buffer || (!buffer->_hostPtr && !buffer->_shadow.map)) continue;
        if (!copies) copies = [NSMutableSet new];
        [copies addObject:buffer];
    }
    return copies.allObjects;
}
static void nvmtl_prepare_submission_copies(NVMTLSubmissionPart *part) {
    if (part->copyInputsPrepared) return;
    // A sealed part's membership and its buffers' backing modes do not change.
    // The ahead pass can retry a held part many times: discover its upload
    // backings once, but refresh their bytes only when it actually submits.
    part->copyInputs = nvmtl_submission_copies(part->resources, NO);
    // A caller copy this part only reads (a member recorded read only: a blit copy's source) does not hold it from the
    // submit-ahead while no sealed part may have written that buffer: no GPU write can then be in flight under the copy
    // in of its submission, and nothing copies it back. It is asked again at each try (nvmtl_host_reads_written), since
    // a part sealed after this one was prepared can write it. From pull request 524 of the original project, which
    // decided once here; NVMTL_GSUB_HOST_READS=0: every caller copy holds, as in 3.0.4.
    NVMTLResSet *known = [part->resources isKindOfClass:[NVMTLResSet class]] ? (NVMTLResSet *)part->resources : nil;
    NSMutableArray<NVMTLBuffer *> *reads = nil;
    for (NVMTLBuffer *buffer in part->copyInputs) {
        if (!buffer->_hostPtr) continue;
        if (known && !buffer->_texSeen && nvmtl_gsub_host_reads_on() && ![known isWrittenObject:buffer]) {
            if (!reads) reads = [NSMutableArray new];
            [reads addObject:buffer];
            continue;
        }
        part->hasHostCopies = YES; break;
    }
    part->hostReads = reads;
    part->copyInputsPrepared = YES;
}
// Whether a part sealed since may have written a caller copy this part only reads. Asked under the command-buffer class
// lock, as the commit that lets that part be submitted takes it: a write in flight has always been marked by then.
static BOOL nvmtl_host_reads_written(NVMTLSubmissionPart *part) {
    for (NVMTLBuffer *buffer in part->hostReads) if (__atomic_load_n(&buffer->_gpuWritten, __ATOMIC_ACQUIRE)) return YES;
    return NO;
}
- (BOOL)nvmtlSubmitAhead {
    // a commit still putting its kernel marks in (nvmtlSubmitWithEvents) must not reach the GPU before them
    if (_executionDone || _partsRetiring || _cbError || !_committed || _commitMarking) return NO;
    if (_nextSubmit < _nextPart) _nextSubmit = _nextPart;
    while (_nextSubmit < _parts.count) {
        if (atomic_load(&gsub_inflight) >= nvmtl_gsub_cap()) return NO;
        NVMTLSubmissionPart *part = _parts[_nextSubmit];
        if (![part isKindOfClass:[NVMTLSubmissionPart class]]) return NO;
        if (part->claimed) return NO;
        if (part->waitEvent) {
            if (!nvmtl_evfold_on() || nvmtl_evfold_promised(part->waitEvent) < part->value) return NO;
            part->waitFolded = YES; _nextSubmit++; nvmtl_evfold_census(&gEvFold, "event waits ordered by the channel (no CPU hold)");
            continue;
        }
        if (!part->commands.cb) return NO;
        if (!part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
            if (!nvmtl_evfold_on() || (_nextSubmit + 1 >= _parts.count && (part->signalEvent || part->signals.count))) return NO;
            [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
            nvmtl_vk_cmd_abandon(&part->commands);
            part->aheadEmpty = YES; _nextSubmit++;
            nvmtl_evfold_promise_part(part);
            nvmtl_evfold_census(&gEvFoldEmpty, "empty split parts retired by the ahead pass");
            continue;
        }
        nvmtl_prepare_submission_copies(part);
        {
            static int hold = -1;
            if (hold < 0) { const char *e = getenv("NVMTL_GSUB_HOSTPTR_LIFT"); hold = (e && *e && *e != '0') ? 0 : 1; }
            if (hold && (part->hasHostCopies || nvmtl_host_reads_written(part))) return NO;
        }
        nvmtl_inflight *f = nvmtl_vk_inflight_new();
        if (!f) return NO;
        for (NVMTLBuffer *buffer in part->copyInputs) nvmtl_buffer_sync_in(buffer);
        const BOOL afterSubmit = nvmtl_scheduled_after_submit_on();
        if (!afterSubmit) [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        const int r = nvmtl_vk_submit_begin(&part->commands, f);
        _nextSubmit++;
        if (r) {
            nvmtl_vk_inflight_free(f);
            part->aheadFailed = r;
            return NO;
        }
        part->inflight = f;
        nvmtl_vk_fence_arm(&self->_fence, (uint32_t)(_nextSubmit - 1), f);
        // the queue has accepted the part and its kernel fence is armed (a refused one is reported by the worker)
        if (afterSubmit) [self nvmtlMarkScheduled];
        nvmtl_evfold_promise_part(part);
        const unsigned long long n = atomic_fetch_add(&gsub_inflight, 1) + 1;
        if (n > atomic_load(&gsub_peak)) atomic_store(&gsub_peak, n);
        atomic_fetch_add(&gsub_ahead, 1);
        nvmtl_gsub_census();
    }
    return YES;
}
static void nvmtl_ahead_kick(void);
static void nvmtl_gsub_ahead_pass1(void);
static void nvmtl_gsub_ahead_pass(void) {
    for (int round = 0; round < 64; round++) {
        const unsigned long long before = atomic_load(&gEvFold);
        nvmtl_gsub_ahead_pass1();
        if (atomic_load(&gEvFold) == before) break;
    }
}
static void nvmtl_gsub_ahead_pass1(void) {
    NSMutableSet *queues = [NSMutableSet new];
    for (NVMTLCommandBuffer *cb in nvmtl_pending_buffers) {
        id q = cb->_queue;
        if (!q || [queues containsObject:q]) continue;
        [queues addObject:q];
        for (NVMTLQueueReservation *r in [cb->_queue->_reservations copy]) {
            NVMTLCommandBuffer *b = r->buffer;
            if (!b) continue;
            if (![b nvmtlSubmitAhead]) break;
        }
    }
}
- (BOOL)nvmtlAdvancePart {
    if (_executionDone) return NO;
    if (_cbError) { [self nvmtlFinishExecution:_cbError]; return YES; }
    if (_nextPart >= _parts.count) { [self nvmtlFinishExecution:nil]; return YES; }
    NVMTLSubmissionPart *part = _parts[_nextPart];
    BOOL ahead;   // claimed under the class lock: the commit-time pass stops at a claimed part
    @synchronized ([NVMTLCommandBuffer class]) { ahead = part->inflight || part->aheadFailed; part->claimed = YES; }
    if (part->waitEvent && !ahead && !part->waitFolded) {
        if (![part->waitEvent respondsToSelector:@selector(signaledValue)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot wait on an event from another backend"}]];
            return YES;
        }
        uint64_t have = ((uint64_t(*)(id,SEL))objc_msgSend)(part->waitEvent,@selector(signaledValue));
        if (have < part->value) {
            @synchronized ([NVMTLCommandBuffer class]) { part->claimed = NO; }
            // a shared event another process may signal: its listener pumps this process when the value comes
            if ([part->waitEvent respondsToSelector:@selector(nvmtlWakeWhen:)])
                ((void(*)(id,SEL,uint64_t))objc_msgSend)(part->waitEvent, @selector(nvmtlWakeWhen:), part->value);
            return NO;
        }
    }
    if (!ahead && part->commands.cb && !part->encoders && !part->resources.count && !part->surfaces.count && !part->scratch.count && nvmtl_skip_empty_on()) {
        [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        nvmtl_vk_cmd_abandon(&part->commands);
        const unsigned long long k = atomic_fetch_add(&gSkipEmpty, 1);
        if (!k || ((k + 1) & 0xFFF) == 0) nvlog("commit: %llu empty submission parts NOT submitted (no encoder, no resources) - each WAS a full submit + wait", k + 1);
    }
    if (part->commands.cb || ahead) {
        // From pull request 524 of the original project: "scheduled" once the queue has accepted the part (and its
        // kernel fence is armed), not before the copies in and the submission. WAS: before, so a scheduled handler that
        // hands a surface to another process could run before anything held it. NVMTL_SCHEDULED_AFTER_SUBMIT=0: before.
        const BOOL afterSubmit = nvmtl_scheduled_after_submit_on();
        if (!afterSubmit) [self nvmtlMarkScheduled];
        if (!_legacyKernelStart) _legacyKernelStart = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
        int result;
        if (part->inflight || part->aheadFailed) {
            if (afterSubmit) [self nvmtlMarkScheduled];   // accepted (or refused) when the ahead pass submitted it
            result = part->inflight ? nvmtl_gsub_finish(part) : part->aheadFailed;
        }
        else {
            nvmtl_prepare_submission_copies(part);
            for (NVMTLBuffer *buffer in part->copyInputs) nvmtl_buffer_sync_in(buffer);
            // A worker-owned part is an ordering barrier until QueueSubmit has
            // accepted it. Publish that progress before waiting on its fence so
            // the ahead lane can issue later parts in the same queue.
            nvmtl_inflight *f = nvmtl_vk_inflight_new();
            if (!f) {
                result = nvmtl_vk_submit_wait(&part->commands);
                if (afterSubmit) [self nvmtlMarkScheduled];
            }
            else {
                result = nvmtl_vk_submit_begin(&part->commands, f);
                if (!result) {
                    nvmtl_vk_fence_arm(&self->_fence, (uint32_t)_nextPart, f);
                    if (afterSubmit) [self nvmtlMarkScheduled];
                    @synchronized ([NVMTLCommandBuffer class]) {
                        if (_nextSubmit <= _nextPart) _nextSubmit = _nextPart + 1;
                        nvmtl_evfold_promise_part(part);
                    }
                    if (nvmtl_gsub_ahead_on()) nvmtl_ahead_kick();
                    result = nvmtl_vk_submit_finish(f);
                }
                else if (afterSubmit) [self nvmtlMarkScheduled];
                // Retain uncertain submission state on an error, as the ahead
                // path does; the owning part enters quarantine on device loss.
                if (!result) nvmtl_vk_inflight_free(f);
            }
        }
        if (result == -2) {
            if (!nvmtl_quarantined_parts) nvmtl_quarantined_parts = [NSMutableArray new];
            [nvmtl_quarantined_parts addObject:part];
        }
        if (result == 0) [self nvmtlCollectDeviceTiming:&part->commands];
        BOOL published = result == 0;
        if (published) {
            // the GPU has finished this part: its surfaces' kernel marks are released (nvmtl_ws_part_landed) before the
            // surface work below, which takes the surface's own lock.
            // Without the early ordering the part's own textures are published here, in the same pass as what the
            // releases freed, so the planes of a two-plane surface are copied out together there too.
            NSMutableArray *settled = [NSMutableArray new];
            NSMutableArray *publish = [NSMutableArray new];
            for (NVMTLTexture *texture in nvmtl_ws_part_landed(self, _nextPart, settled)) {
                NVMTLDeferredPublication *d = [NVMTLDeferredPublication new];
                d->texture = texture; d->dirtied = NO; d->owner = self;
                [publish addObject:d];
            }
            [publish addObjectsFromArray:settled];
            if (!nvmtl_ws_publish_settled(publish, self)) published = NO;
            for (NVMTLBuffer *buffer in nvmtl_submission_copies(part->resources, YES)) nvmtl_buffer_sync_out(buffer);
            if (published) [self nvmtlScheduledAfterPublished];
        }
        if (!published) {
            // -3: the command buffer was made after the GPU was lost. Metal reports a removed GPU as DeviceRemoved (11).
            if (result == -3) {
                [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:11
                    userInfo:@{NSLocalizedDescriptionKey:@"The GPU was lost; this command buffer was not executed"}]];
                return YES;
            }
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:result ? @"GPU event segment submission failed" : @"Could not publish event segment writes"}]];
            return YES;
        }
    }
    if (part->signalEvent) {
        if (![part->signalEvent respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(part->signalEvent,@selector(setSignaledValue:),part->value);
    }
    for (NSArray *s in part->signals) {
        id event = s[0];
        if (![event respondsToSelector:@selector(setSignaledValue:)]) {
            [self nvmtlFinishExecution:[NSError errorWithDomain:MTLCommandBufferErrorDomain code:MTLCommandBufferErrorInternal
                userInfo:@{NSLocalizedDescriptionKey:@"Cannot signal an event from another backend"}]];
            return YES;
        }
        ((void(*)(id,SEL,uint64_t))objc_msgSend)(event, @selector(setSignaledValue:), [s[1] unsignedLongLongValue]);
    }
    @synchronized ([NVMTLCommandBuffer class]) { _parts[_nextPart++] = [NSNull null]; }
    if (_nextPart == _parts.count) { nvtrace("COMPLETE cb %p t=%llu", (__bridge void *)self, (unsigned long long)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000));
        [self nvmtlFinishExecution:nil]; }
    return YES;
}
- (void)nvmtlSubmitWithEvents {
    @synchronized ([NVMTLCommandBuffer class]) {
        if (_committed) return;
        [self nvmtlReserveQueue];
        _committed = YES; _commitMarking = YES;
        if (!__atomic_load_n(&_rep, __ATOMIC_ACQUIRE)) __atomic_store_n(&_rep, nvmtl_ep_enter(), __ATOMIC_RELEASE);
        [_completionCondition lock]; _cbstatus = MTLCommandBufferStatusCommitted; [_completionCondition unlock];
        [self nvmtlSealPartWithSignal:nil value:0 restart:NO];
    }
    // the commit's kernel marks can wait for the accelerator lock, so they go in outside the class lock (see
    // nvmtl_ws_mark_pending). This command buffer is committed and holds its queue reservation, but nothing submits it
    // (_commitMarking stops the submit-ahead pass) or completes it (it is not pending yet) before its marks are in.
    nvmtl_ws_mark_pending(self);
    @synchronized ([NVMTLCommandBuffer class]) {
        _commitMarking = NO;
        nvmtl_surface_register_writes(self);
        nvmtl_busy_mark_commit(self);
        if (!nvmtl_pending_buffers) nvmtl_pending_buffers = [NSMutableArray new];
        [nvmtl_pending_buffers addObject:self];
        nvmtl_pump_buffers();
    }
}
@end

static void nvmtl_pump_buffers_sync(void) {
    @synchronized ([NVMTLCommandBuffer class]) {
        if (nvmtl_pumping) return;
        nvmtl_pumping = YES;
        BOOL progress;
        do {
            progress = NO;
            for (NVMTLCommandBuffer *cb in [nvmtl_pending_buffers copy]) {
                NSMutableArray *reservations = cb->_queue->_reservations;
                while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                    [reservations removeObjectAtIndex:0];
                if (reservations.firstObject != cb->_reservation) continue;
                if ([cb nvmtlAdvancePart]) progress = YES;
                if (cb->_executionDone) {
                    [cb nvmtlReleaseReservation];
                    [nvmtl_pending_buffers removeObjectIdenticalTo:cb];
                    [cb nvmtlFinishCallbacks];
                }
            }
        } while (progress);
        nvmtl_pumping = NO;
    }
}

static uint64_t nvmtl_pump_generation;
static BOOL nvmtl_commit_ahead_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_COMMIT_AHEAD"); on = !(e && e[0] == '0');
        nvlog("commit: submit-ahead %s (NVMTL_COMMIT_AHEAD=%s)", on ? "also runs at commit while the worker waits" : "runs on the worker only", e ? e : "unset"); }
    return on;
}
// The commit-time ahead pass submits (host copies in, vkQueueSubmit) with the class lock held. On the committing thread
// that stalled WindowServer's window drags on the 2.3.6 kexts within a few thousand flips (I-069, N-160 against N-166),
// so a commit only asks for a pass and returns; one pass at a time runs on nvmtl.ahead. A request that arrives while a
// pass runs makes it run once more, so no commit is left waiting for the worker.
static atomic_int nvmtl_ahead_state; // 0 idle, 1 running, 2 running and asked again
static void nvmtl_ahead_kick(void) {
    static dispatch_once_t once; static dispatch_queue_t ahead;
    dispatch_once(&once, ^{ ahead = dispatch_queue_create("nvmtl.ahead", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0)); });
    if (atomic_exchange(&nvmtl_ahead_state, 2) != 0) return;
    dispatch_async(ahead, ^{
        do {
            atomic_store(&nvmtl_ahead_state, 1);
            @autoreleasepool { @synchronized ([NVMTLCommandBuffer class]) { if (nvmtl_pumping) nvmtl_gsub_ahead_pass(); } }
            int running = 1;
            if (atomic_compare_exchange_strong(&nvmtl_ahead_state, &running, 0)) break;
        } while (1);
    });
}
static void nvmtl_pump_buffers(void) {
    static dispatch_once_t once; static dispatch_queue_t worker;
    const BOOL async = nvmtl_async_commit_on();
    if (async) dispatch_once(&once, ^{ worker = dispatch_queue_create("nvmtl.execution", DISPATCH_QUEUE_SERIAL); });
    if (!async) { nvmtl_vk_clock_refresh(); nvmtl_pump_buffers_sync(); return; }
    @synchronized ([NVMTLCommandBuffer class]) {
        if (!nvmtl_pending_buffers.count) return;
        ++nvmtl_pump_generation;
        if (nvmtl_pumping) {
            // the worker may be blocked on an earlier part; without this the commit is scheduled only after that wait
            if (nvmtl_commit_ahead_on() && nvmtl_gsub_ahead_on()) nvmtl_ahead_kick();
            return;
        }
        nvmtl_pumping = YES;
        dispatch_async(worker, ^{
            for (;;) { @autoreleasepool {
                nvmtl_vk_clock_refresh();
                NSArray *batch; uint64_t generation;
                @synchronized ([NVMTLCommandBuffer class]) {
                    if (nvmtl_gsub_ahead_on()) nvmtl_gsub_ahead_pass();
                    batch = [nvmtl_pending_buffers copy]; generation = nvmtl_pump_generation;
                }
                BOOL progress = NO;
                for (NVMTLCommandBuffer *cb in batch) {
                    BOOL eligible;
                    @synchronized ([NVMTLCommandBuffer class]) {
                        NSMutableArray *reservations = cb->_queue->_reservations;
                        while (reservations.count && !((NVMTLQueueReservation *)reservations.firstObject)->buffer)
                            [reservations removeObjectAtIndex:0];
                        eligible = reservations.firstObject == cb->_reservation;
                    }
                    if (!eligible) continue;
                    if ([cb nvmtlAdvancePart]) progress = YES;
                    @synchronized ([NVMTLCommandBuffer class]) {
                        if (cb->_executionDone) {
                            [cb nvmtlReleaseReservation];
                            [nvmtl_pending_buffers removeObjectIdenticalTo:cb];
                            [cb nvmtlFinishCallbacks];
                        }
                    }
                }
                @synchronized ([NVMTLCommandBuffer class]) {
                    if (!progress && generation == nvmtl_pump_generation) {
                        nvmtl_pumping = NO; return;
                    }
                }
            } }
        });
    }
}

// NVMTL_GL_FAST_FLUSH=0: -commitAndWaitUntilSubmitted only waits for nvmtl.ahead or the worker to submit its command
// buffer, as in 3.0.5. Otherwise outside WindowServer the committing thread runs that submit-ahead step for its own
// command buffer first (nvmtl_fast_flush.h says why nothing the caller sees changes). Read once.
static BOOL nvmtl_gl_fast_flush_on(void) {
    static int on = -1;
    if (on < 0) { const char *e = getenv("NVMTL_GL_FAST_FLUSH"); on = nvmtl_fast_flush_env_on(e);
        nvlog("commit: commitAndWaitUntilSubmitted %s (NVMTL_GL_FAST_FLUSH=%s)",
              on ? "submits its own command buffer ahead on the committing thread outside WindowServer" : "waits for the submit-ahead thread",
              e ? e : "unset"); }
    return on;
}
static _Atomic unsigned long long gFastFlush, gFastFlushScheduled;
// The submit-ahead step nvmtl.ahead would run for this command buffer, on the thread that is about to sleep until it has
// run: the same nvmtlSubmitAhead decisions, under the same class lock, over the same queue's reservations in order, but
// stopping at this command buffer. The asynchronous request made at commit stays, so later command buffers and other
// queues are submitted as before, and a command buffer this step cannot submit is waited for as before.
static void nvmtl_fast_flush_submit(NVMTLCommandBuffer *cb, BOOL windowServer) {
    if (windowServer || !nvmtl_gl_fast_flush_on()) return;
    BOOL ran = NO, scheduled = NO;
    @autoreleasepool { @synchronized ([NVMTLCommandBuffer class]) {
        if (nvmtl_fast_flush_inline(YES, windowServer, nvmtl_gsub_ahead_on(), nvmtl_commit_ahead_on(), nvmtl_pumping,
                                    cb->_committed, cb->_executionDone)) {
            ran = YES;
            for (NVMTLQueueReservation *r in [cb->_queue->_reservations copy]) {
                NVMTLCommandBuffer *b = r->buffer;
                if (!b) continue;
                if (nvmtl_fast_flush_walk_stops([b nvmtlSubmitAhead], b == cb)) break;
            }
            [cb->_completionCondition lock]; scheduled = cb->_wasScheduled || cb->_executionDone; [cb->_completionCondition unlock];
        }
    } }
    if (!ran) return;
    const unsigned long long k = atomic_fetch_add(&gFastFlush, 1) + 1;
    const unsigned long long s = scheduled ? atomic_fetch_add(&gFastFlushScheduled, 1) + 1 : atomic_load(&gFastFlushScheduled);
    if (nvmtl_fast_flush_census_due(k))
        nvlog("commit: fast flush %llu of %llu flushes that ran the step on the committing thread were scheduled when it returned "
              "(the rest waited for the worker or nvmtl.ahead; flushes the step skipped, the worker not pumping, are not counted)", s, k);
}

static uint64_t nvmtl_event_read(NSCondition *condition, uint64_t *storage) {
    [condition lock]; uint64_t value = *storage; [condition unlock]; return value;
}
static void nvmtl_event_signal(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, uint64_t value) {
    NSMutableArray *ready = [NSMutableArray new];
    [condition lock];
    if (value > *storage) *storage = value;
    value = *storage;
    for (NSArray *notification in notifications)
        if ([notification[1] unsignedLongLongValue] <= value) [ready addObject:notification];
    [notifications removeObjectsInArray:ready];
    [condition broadcast]; [condition unlock];
    for (NSArray *notification in ready) {
        MTLSharedEventListener *listener = notification[0];
        MTLSharedEventNotificationBlock block = notification[2];
        dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
    }
    nvmtl_pump_buffers();
}
static void nvmtl_event_notify(id event, NSCondition *condition, uint64_t *storage,
                              NSMutableArray *notifications, MTLSharedEventListener *listener,
                              uint64_t wanted, MTLSharedEventNotificationBlock block) {
    if (!listener || !block) return;
    [condition lock]; uint64_t value = *storage;
    if (value < wanted) [notifications addObject:@[listener, @(wanted), [block copy]]];
    [condition unlock];
    if (value >= wanted) dispatch_async(listener.dispatchQueue, ^{ block(event, value); });
}
static BOOL nvmtl_event_wait(NSCondition *condition, uint64_t *storage, uint64_t wanted, uint64_t milliseconds) {
    NSDate *deadline = milliseconds == UINT64_MAX ? nil : [NSDate dateWithTimeIntervalSinceNow:(double)milliseconds / 1000.0];
    [condition lock];
    while (*storage < wanted) {
        if (!milliseconds) break;
        if (deadline) { if (![condition waitUntilDate:deadline]) break; }
        else [condition wait];
    }
    BOOL done = *storage >= wanted; [condition unlock]; return done;
}
