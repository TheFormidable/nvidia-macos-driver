/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Metal's IO command queue (MTLIOCommandQueue, Metal.framework's own _MTLIOCommandQueue over the
 * driver's command queue and shared event) on the driver's device, as an ordinary process. Writes a file of known
 * bytes (raw, and compressed with MTLIOCreateCompressionContext), loads it through IO command buffers into a shared
 * buffer, a private buffer (read back by a blit), CPU memory (loadBytes) and a private RGBA8 texture (read back by a
 * blit), and compares every byte. Reads NVRM's fault counters before and after. usage: io_queue_test DIR
 * The device is the system's (the installed driver): nothing of this tree is loaded. Plan-1 found it working as it is:
 * Metal.framework's own MTLIOAccelDevice implements the IO queue over the driver's command queue and shared event.
 * Build: clang -fobjc-arc -framework Foundation -framework Metal -o io_queue_test io_queue_test.m
 */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <sys/sysctl.h>

static void counters(const char *when)
{
    const char *n[4] = { "debug.nvrm_xid_count", "debug.nvrm_chan_recovered", "debug.nvrm_chan_gave_up", "debug.nvrm_chan_dropped" };
    printf("counters %s:", when);
    for (int i = 0; i < 4; i++) { int v = -1; size_t l = sizeof v; sysctlbyname(n[i], &v, &l, NULL, 0); printf(" %d", v); }
    printf("\n");
}
static const char *st(MTLIOStatus s)
{
    switch (s) { case MTLIOStatusPending: return "pending"; case MTLIOStatusCancelled: return "cancelled";
                 case MTLIOStatusError: return "error"; case MTLIOStatusComplete: return "complete"; }
    return "?";
}
static int cmp(const char *what, const uint8_t *got, const uint8_t *want, size_t n)
{
    size_t bad = 0, first = (size_t)-1;
    for (size_t i = 0; i < n; i++) if (got[i] != want[i]) { if (first == (size_t)-1) first = i; bad++; }
    if (!bad) printf("%-34s %zu bytes EQUAL\n", what, n);
    else printf("%-34s %zu bytes, %zu DIFFER (first at %zu: 0x%02x, want 0x%02x)\n", what, n, bad, first, got[first], want[first]);
    return bad ? 1 : 0;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        setvbuf(stdout, NULL, _IOLBF, 0);
        if (argc < 2) { fprintf(stderr, "usage: io_queue_test DIR\n"); return 2; }
        NSString *dir = [NSString stringWithUTF8String:argv[1]];
        counters("before");
        id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
        if (!dev) { printf("no device\n"); return 2; }
        printf("device %s\n", dev.name.UTF8String);
        const size_t W = 256, H = 256, N = W * H * 4;   /* 256 KiB: a texture's worth */
        uint8_t *data = malloc(N);
        uint32_t x = 0x12345678u;
        for (size_t i = 0; i < N; i++) { x = x * 1664525u + 1013904223u; data[i] = (uint8_t)(i % 7 == 0 ? x >> 24 : (i * 13) & 0xff); }
        NSString *raw = [dir stringByAppendingPathComponent:@"io-raw.bin"];
        NSString *lz = [dir stringByAppendingPathComponent:@"io-lz4.bin"];
        [[NSData dataWithBytesNoCopy:data length:N freeWhenDone:NO] writeToFile:raw atomically:NO];
        MTLIOCompressionContext ctx = MTLIOCreateCompressionContext(lz.fileSystemRepresentation, MTLIOCompressionMethodLZ4, 64 * 1024);
        if (!ctx) { printf("MTLIOCreateCompressionContext: NULL\n"); return 2; }
        MTLIOCompressionContextAppendData(ctx, data, N);
        MTLIOCompressionStatus cs = MTLIOFlushAndDestroyCompressionContext(ctx);
        NSDictionary *a = [[NSFileManager defaultManager] attributesOfItemAtPath:lz error:nil];
        printf("compressed file: status %ld, %llu bytes (raw %zu)\n", (long)cs, [a fileSize], N);

        NSError *err = nil;
        id<MTLIOFileHandle> hraw = [dev newIOFileHandleWithURL:[NSURL fileURLWithPath:raw] error:&err];
        printf("newIOFileHandleWithURL: %s %s\n", hraw ? object_getClassName(hraw) : "nil", err ? err.description.UTF8String : "");
        err = nil;
        id<MTLIOFileHandle> hlz = [dev newIOFileHandleWithURL:[NSURL fileURLWithPath:lz] compressionMethod:MTLIOCompressionMethodLZ4 error:&err];
        printf("newIOFileHandleWithURL:compressionMethod: %s %s\n", hlz ? object_getClassName(hlz) : "nil", err ? err.description.UTF8String : "");
        MTLIOCommandQueueDescriptor *qd = [MTLIOCommandQueueDescriptor new];
        qd.type = MTLIOCommandQueueTypeConcurrent; qd.priority = MTLIOPriorityNormal;
        err = nil;
        id<MTLIOCommandQueue> q = [dev newIOCommandQueueWithDescriptor:qd error:&err];
        printf("newIOCommandQueueWithDescriptor: %s %s\n", q ? object_getClassName(q) : "nil", err ? err.description.UTF8String : "");
        if (!q || !hraw) return 2;
        id<MTLCommandQueue> cq = [dev newCommandQueue];
        int fails = 0;
        id<MTLIOFileHandle> hs[2] = { hraw, hlz };
        const char *names[2] = { "raw", "lz4" };
        for (int k = 0; k < 2; k++) {
            if (!hs[k]) { printf("%s: no handle\n", names[k]); fails++; continue; }
            id<MTLBuffer> shared = [dev newBufferWithLength:N options:MTLResourceStorageModeShared];
            id<MTLBuffer> priv = [dev newBufferWithLength:N options:MTLResourceStorageModePrivate];
            id<MTLBuffer> back = [dev newBufferWithLength:N options:MTLResourceStorageModeShared];
            id<MTLBuffer> tback = [dev newBufferWithLength:N options:MTLResourceStorageModeShared];
            memset(shared.contents, 0xaa, N); memset(back.contents, 0xbb, N); memset(tback.contents, 0xcc, N);
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:W height:H mipmapped:NO];
            td.storageMode = MTLStorageModePrivate; td.usage = MTLTextureUsageShaderRead;
            id<MTLTexture> tex = [dev newTextureWithDescriptor:td];
            uint8_t *cpu = malloc(N); memset(cpu, 0xdd, N);
            id<MTLIOCommandBuffer> io = [q commandBuffer];
            [io loadBuffer:shared offset:0 size:N sourceHandle:hs[k] sourceHandleOffset:0];
            [io loadBuffer:priv offset:0 size:N sourceHandle:hs[k] sourceHandleOffset:0];
            [io loadBytes:cpu size:N sourceHandle:hs[k] sourceHandleOffset:0];
            [io loadTexture:tex slice:0 level:0 size:MTLSizeMake(W, H, 1) sourceBytesPerRow:W * 4 sourceBytesPerImage:N
               destinationOrigin:MTLOriginMake(0, 0, 0) sourceHandle:hs[k] sourceHandleOffset:0];
            NSDate *t0 = [NSDate date];
            [io commit];
            [io waitUntilCompleted];
            printf("%s: IO command buffer %s in %.2f ms%s%s\n", names[k], st(io.status), -[t0 timeIntervalSinceNow] * 1e3,
                   io.error ? " error " : "", io.error ? io.error.description.UTF8String : "");
            id<MTLCommandBuffer> cb = [cq commandBuffer];
            id<MTLBlitCommandEncoder> b = [cb blitCommandEncoder];
            [b copyFromBuffer:priv sourceOffset:0 toBuffer:back destinationOffset:0 size:N];
            [b copyFromTexture:tex sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(W, H, 1)
                      toBuffer:tback destinationOffset:0 destinationBytesPerRow:W * 4 destinationBytesPerImage:N];
            [b endEncoding];
            [cb commit];
            [cb waitUntilCompleted];
            printf("%s: read-back command buffer status %ld\n", names[k], (long)cb.status);
            char w[64];
            snprintf(w, sizeof w, "%s shared buffer", names[k]); fails += cmp(w, shared.contents, data, N);
            snprintf(w, sizeof w, "%s private buffer (blit back)", names[k]); fails += cmp(w, back.contents, data, N);
            snprintf(w, sizeof w, "%s loadBytes", names[k]); fails += cmp(w, cpu, data, N);
            snprintf(w, sizeof w, "%s private texture (blit back)", names[k]); fails += cmp(w, tback.contents, data, N);
            free(cpu);
        }
        counters("after");
        printf("io_queue_test: %d comparison(s) failed\n", fails);
        return fails ? 1 : 0;
    }
}
