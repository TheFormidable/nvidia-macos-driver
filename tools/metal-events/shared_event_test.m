/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * shared_event_test PLUGIN NVK.dylib DIR: shared events between two processes through the plugin (a development build, opened
 * here and its NVMTLDevice made over the NVAccel service as plugin_run does: nothing installed is loaded).
 * The parent makes a shared event and its handle, hands the handle's port to a child (mach_ports_register before
 * posix_spawn, mach_ports_lookup there; an app would send the handle over XPC, whose decoding gives the handle the same
 * port), and the child makes its event with -newSharedEventWithHandle:. Then:
 *   1  the parent signals 1 from the CPU; the child's listener block runs (with the child's own event)
 *   2  the child commits a command buffer that waits for 2, fills a buffer and signals 3; the parent sees 1 (the
 *      child's work has not run), signals 2 from the CPU, and waits for 3: the child's GPU wait was released by
 *      another process and its GPU signal reached this one
 *   3  the parent commits a command buffer that signals 4; the child's listener block at 4 runs
 * With NVMTL_SHARED_EVENT_HANDLES=0 (the escape: every event stays in its process, as in 3.0.48) the parent only checks
 * that -newSharedEventHandle and -newSharedEventWithHandle: answer nil.
 * NVRM's fault counters are read before and after in both processes; every wait is limited.
 * PLUGIN: a development build of the plugin (build/build_plugin_dev.sh); the test makes no shader, so the bare build
 * runs without the bundle folder plugin-run.sh makes.
 * Build: clang -fobjc-arc -framework Foundation -framework Metal -framework IOKit -framework IOSurface \
 *          -o shared_event_test shared_event_test.m
 * Run: ./shared_event_test PLUGIN NVK.dylib DIR   (NVMTL_SHARED_EVENT_HANDLES=0: the escape, nil handles)
 * run_shared_event_test.sh runs it on both roads, with the escape, and on a build without the wake (the negative
 * control: there the child's command buffer must never complete, exit 14).
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <IOKit/IOKitLib.h>
#import <objc/runtime.h>
#import <objc/message.h>
#import <mach/mach.h>
#import <spawn.h>
#import <sys/wait.h>
#import <sys/sysctl.h>
#import <crt_externs.h>
#include <dlfcn.h>

static int counters(const char *who, const char *when, int *keep)
{
    const char *n[4] = { "debug.nvrm_xid_count", "debug.nvrm_chan_recovered", "debug.nvrm_chan_gave_up", "debug.nvrm_chan_dropped" };
    int changed = 0;
    printf("%s: counters %s:", who, when);
    for (int i = 0; i < 4; i++) { int v = -1; size_t l = sizeof v; sysctlbyname(n[i], &v, &l, NULL, 0); printf(" %d", v); if (keep) { if (keep[i] != v && keep[i] != -2) changed = 1; keep[i] = v; } }
    printf("\n");
    return changed;
}
static id<MTLDevice> open_device(const char *plugin, const char *nvk, const char *dir, const char *who)
{
    char p[1024];
    setenv("NVMTL_PROCESS_ENV", "1", 1); setenv("NVMTL_ENABLE", "1", 1); setenv("NVMTL_ICD_LIB", nvk, 1);
    snprintf(p, sizeof p, "%s/driver-%s.log", dir, who); setenv("NVMTL_LOG_PATH", p, 1);
    snprintf(p, sizeof p, "%s/aircache", dir); setenv("NVMTL_AIRCACHE", p, 1);
    setenv("MESA_SHADER_CACHE_DISABLE", "true", 1);
    if (!dlopen(plugin, RTLD_NOW | RTLD_LOCAL)) { printf("%s: dlopen: %s\n", who, dlerror()); return nil; }
    Class cls = objc_lookUpClass("NVMTLDevice");
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NVAccel"));
    if (!cls || !svc) { printf("%s: no NVMTLDevice or no NVAccel\n", who); return nil; }
    id<MTLDevice> dev = ((id(*)(id, SEL, io_service_t))objc_msgSend)([cls alloc], sel_registerName("initWithAcceleratorPort:"), svc);
    IOObjectRelease(svc);
    return dev;
}
/* what XPC's decoding of a handle gives the child: an object answering what -initWithSharedEvent: asks (-eventPort,
   -label, -labelTraceID) for the port that came over */
@interface PortOnly : NSObject { @public mach_port_t _port; } @end
@implementation PortOnly
- (mach_port_t)eventPort { return _port; }
- (NSString *)label { return @"sevtest"; }
- (uint64_t)labelTraceID { return 0; }
@end
static double now_ms(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC) / 1e6; }

static int child(const char *plugin, const char *nvk, const char *dir)
{
    int keep[4] = { -2, -2, -2, -2 };
    counters("child", "before", keep);
    id<MTLDevice> dev = open_device(plugin, nvk, dir, "child");
    if (!dev) return 10;
    mach_port_t *ports = NULL; mach_msg_type_number_t n = 0;
    if (mach_ports_lookup(mach_task_self(), &ports, &n) || !n || !MACH_PORT_VALID(ports[0])) { printf("child: no port\n"); return 11; }
    /* the handle as XPC's decoding would give it: one naming that port (initWithSharedEvent: asks the event for
       -eventPort, -label and -labelTraceID) */
    PortOnly *po = [PortOnly new]; po->_port = ports[0];
    MTLSharedEventHandle *h = ((id(*)(id, SEL, id))objc_msgSend)([MTLSharedEventHandle alloc], sel_registerName("initWithSharedEvent:"), po);
    printf("child: handle for port %u: eventPort %u, label %s\n", ports[0], ((mach_port_t(*)(id, SEL))objc_msgSend)(h, sel_registerName("eventPort")), h.label.UTF8String);
    id<MTLSharedEvent> ev = [dev newSharedEventWithHandle:h];
    printf("child: newSharedEventWithHandle: -> %s, value %llu\n", ev ? object_getClassName(ev) : "nil", ev ? ev.signaledValue : 0);
    if (!ev) return 12;
    MTLSharedEventListener *l = [[MTLSharedEventListener alloc] init];
    dispatch_semaphore_t s1 = dispatch_semaphore_create(0), s4 = dispatch_semaphore_create(0);
    __block int same1 = 0, same4 = 0;
    [ev notifyListener:l atValue:1 block:^(id<MTLSharedEvent> e, uint64_t v) { same1 = e == ev; printf("child: listener at 1 ran (value %llu, own event %d)\n", v, same1); dispatch_semaphore_signal(s1); }];
    if (dispatch_semaphore_wait(s1, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC))) { printf("child: listener at 1 did NOT run in 5 s\n"); return 13; }
    /* 2: a GPU wait another process releases */
    id<MTLCommandQueue> q = [dev newCommandQueue];
    id<MTLBuffer> b = [dev newBufferWithLength:4096 options:MTLResourceStorageModeShared];
    memset(b.contents, 0, 4096);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    [cb encodeWaitForEvent:ev value:2];
    id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
    [be fillBuffer:b range:NSMakeRange(0, 4096) value:0x5a];
    [be endEncoding];
    [cb encodeSignalEvent:ev value:3];
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    __block double t_done = 0;
    [cb addCompletedHandler:^(id<MTLCommandBuffer> c) { t_done = now_ms(); dispatch_semaphore_signal(done); }];
    double t_commit = now_ms();
    [cb commit];
    printf("child: committed the command buffer that waits for 2\n");
    [ev notifyListener:l atValue:4 block:^(id<MTLSharedEvent> e, uint64_t v) { same4 = e == ev; printf("child: listener at 4 ran (value %llu, own event %d)\n", v, same4); dispatch_semaphore_signal(s4); }];
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC))) { printf("child: the command buffer did NOT complete in 10 s (status %ld)\n", (long)cb.status); return 14; }
    const uint8_t *c = b.contents; int filled = 1;
    for (int i = 0; i < 4096; i++) filled &= c[i] == 0x5a;
    printf("child: command buffer status %ld after %.1f ms, buffer %s\n", (long)cb.status, t_done - t_commit, filled ? "filled" : "NOT filled");
    if (cb.status != MTLCommandBufferStatusCompleted || !filled) return 15;
    /* 3: the parent's GPU signal */
    if (dispatch_semaphore_wait(s4, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC))) { printf("child: listener at 4 did NOT run in 10 s\n"); return 16; }
    int rose = counters("child", "after", keep);
    return (same1 && same4 && !rose) ? 0 : 17;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        if (argc >= 5 && !strcmp(argv[1], "child")) return child(argv[2], argv[3], argv[4]);
        if (argc < 4) { fprintf(stderr, "usage: shared_event_test PLUGIN NVK.dylib DIR\n"); return 2; }
        const char *plugin = argv[1], *nvk = argv[2], *dir = argv[3];
        int keep[4] = { -2, -2, -2, -2 };
        counters("parent", "before", keep);
        const char *on = getenv("NVMTL_SHARED_EVENT_HANDLES");
        id<MTLDevice> dev = open_device(plugin, nvk, dir, "parent");
        if (!dev) return 2;
        printf("parent: device %s, NVMTL_SHARED_EVENT_HANDLES=%s\n", dev.name.UTF8String, on ? on : "unset");
        id<MTLSharedEvent> ev = [dev newSharedEvent];
        MTLSharedEventHandle *h = [ev newSharedEventHandle];
        mach_port_t port = h ? ((mach_port_t(*)(id, SEL))objc_msgSend)(h, sel_registerName("eventPort")) : MACH_PORT_NULL;
        printf("parent: newSharedEventHandle -> %s, port %u\n", h ? object_getClassName(h) : "nil", port);
        id<MTLSharedEvent> again = [dev newSharedEventWithHandle:h];
        if (on && on[0] == '0') {
            printf("parent: handles off: handle %s, newSharedEventWithHandle: %s (both nil is the escape, as 3.0.48)\n", h ? "made" : "nil", again ? "made" : "nil");
            int rose = counters("parent", "after", keep);
            return (!h && !again && !rose) ? 0 : 1;
        }
        if (!h || !MACH_PORT_VALID(port)) return 3;
        printf("parent: the same process opens its own handle: %s, value %llu\n", again ? object_getClassName(again) : "nil", again ? again.signaledValue : 0);
        mach_port_t ports[1] = { port };
        mach_ports_register(mach_task_self(), ports, 1);
        pid_t pid; char *args[] = { argv[0], "child", (char *)plugin, (char *)nvk, (char *)dir, NULL };
        int sr = posix_spawn(&pid, argv[0], NULL, NULL, args, *_NSGetEnviron());
        mach_ports_register(mach_task_self(), NULL, 0);
        if (sr) { printf("parent: posix_spawn %d\n", sr); return 4; }
        usleep(1500 * 1000);   /* the child makes its device */
        printf("parent: signal 1 (CPU)\n");
        ev.signaledValue = 1;
        usleep(1000 * 1000);   /* the child commits its waiting command buffer */
        uint64_t before2 = ev.signaledValue;
        printf("parent: value before signalling 2: %llu (3 would mean the child's wait did not hold)\n", before2);
        double t2 = now_ms();
        ev.signaledValue = 2;
        BOOL got3 = [ev waitUntilSignaledValue:3 timeoutMS:5000];
        printf("parent: the child's GPU signal of 3 %s, %.1f ms after the CPU signal of 2\n", got3 ? "seen" : "NOT seen in 5 s", now_ms() - t2);
        id<MTLCommandQueue> q = [dev newCommandQueue];
        id<MTLCommandBuffer> cb = [q commandBuffer];
        [cb encodeSignalEvent:ev value:4];
        [cb commit];
        [cb waitUntilCompleted];
        printf("parent: committed a command buffer that signals 4: status %ld, value %llu\n", (long)cb.status, ev.signaledValue);
        int status = 0; pid_t w = 0;
        for (int i = 0; i < 150 && !(w = waitpid(pid, &status, WNOHANG)); i++) usleep(100 * 1000);
        if (!w) { printf("parent: the child did not end in 15 s - killed\n"); kill(pid, SIGKILL); waitpid(pid, &status, 0); }
        int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        int rose = counters("parent", "after", keep);
        printf("parent: child exit %d; result %s\n", code, (code == 0 && before2 == 1 && got3 && !rose) ? "PASS" : "FAIL");
        return (code == 0 && before2 == 1 && got3 && !rose) ? 0 : 1;
    }
}
