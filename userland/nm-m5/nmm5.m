// SPDX-License-Identifier: MIT
// nmm5: the M5 Metal test client (NM lane 3, 5 Dec 2026). A small standalone program whose process name ("nmm5") goes on
// the kernel line as agx-nmv2=nmm5: the kernel then answers MetalPluginName NMAdrenoMetal / MetalPluginClassName
// NMAdrenoMetalDevice to this process only, so Metal loads NativeMetal's /Library/GPUBundles/NMAdrenoMetal.bundle here while
// every other process (WindowServer included) keeps the AdrenoMetal plug-in.
//
// Steps, each one line "nmm5: step <name> PASS|FAIL|SKIP key=value ..." on stdout (flushed at once, so a later crash or hang
// keeps the earlier lines), in order:
//   device   MTLCreateSystemDefaultDevice: name, registryID, the device's class and the image it comes from, the GPU bundle
//            images loaded into this process, a few properties (each guarded: an unimplemented selector is reported, not hit)
//   buffer   a 1 MiB shared buffer written and read back by the CPU
//   blit     one command buffer: fillBuffer 0xA5 over 1 MiB + copyFromBuffer of a pattern; status, error, readback
//   compute  newLibraryWithSource (one kernel: out[i] = in[i] * 3 + k + i), a pipeline, 65536 threads; readback
//   queue    32 command buffers committed back to back (compute k = n, then a blit copy), wait on the last; every status and
//            the last result
//   window   (--window S only) an NSWindow whose content view is a CAMetalLayer of this device; clear-only render passes at
//            30 Hz for S seconds, each drawable presented: frames, nil drawables, completed / presented counts, errors, the
//            drawable's IOSurface id, and whether WindowServer lists the window on screen
// A watchdog ends the process (exit 4) when one step takes longer than its limit (--timeout, default 30 s; window S + 30),
// with "nmm5: step <name> TIMEOUT". Exit 0: all run steps PASS; 1: a step failed; 2: usage; 3: no Metal device; 4: timeout.
//   nmm5 [--window SECONDS] [--no-compute] [--timeout SECONDS] [--json PATH]
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <IOSurface/IOSurface.h>
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#include <mach-o/dyld.h>
#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static NSMutableArray *gSteps;
static NSString *gJsonPath;
static int gFails, gPasses;
static _Atomic uint64_t gDeadline;   // mach_absolute_time units; 0 = none
static const char *_Atomic gStepName = "start";
static double gTicksPerSec;
static double gTimeout = 30;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("nmm5: ", stdout);
    vfprintf(stdout, fmt, ap);
    fputc('\n', stdout);
    fflush(stdout);
    va_end(ap);
}

static double now_s(void) { return (double)mach_absolute_time() / gTicksPerSec; }

static void write_json(int code)
{
    if (!gJsonPath) return;
    NSDictionary *doc = @{@"tool": @"nmm5", @"schema_version": @1, @"exit": @(code), @"passes": @(gPasses),
                          @"fails": @(gFails), @"steps": gSteps ?: @[]};
    NSData *d = [NSJSONSerialization dataWithJSONObject:doc options:NSJSONWritingPrettyPrinted error:nil];
    [d writeToFile:gJsonPath atomically:YES];
}

static void finish(int code)
{
    say("summary: %d PASS, %d FAIL; exit %d", gPasses, gFails, code);
    write_json(code);
    fflush(stdout);
    fflush(stderr);
    // m5b: exit() ran the atexit / C++ static destructors and the process died with a PAC violation
    // (blraaz x8, "nmm5 exit 137") after the summary; _exit skips them so the exit code is ours.
    _exit(code);
}

static void arm(const char *name, double seconds)
{
    atomic_store(&gStepName, name);
    atomic_store(&gDeadline, mach_absolute_time() + (uint64_t)(seconds * gTicksPerSec));
}

static void disarm(void) { atomic_store(&gDeadline, 0); }

static void *watchdog(void *arg)
{
    (void)arg;
    for (;;) {
        sleep(1);
        uint64_t d = atomic_load(&gDeadline);
        if (d != 0 && mach_absolute_time() > d) {
            say("step %s TIMEOUT (the watchdog: the step did not finish in time)", atomic_load(&gStepName));
            gFails++;
            write_json(4);
            fflush(stdout);
            _exit(4);
        }
    }
    return NULL;
}

// one step's line + its JSON record; kv: keys and values in order (values are NSString / NSNumber)
static void step(const char *name, const char *verdict, NSArray *kv)
{
    NSMutableString *line = [NSMutableString string];
    NSMutableDictionary *rec = [NSMutableDictionary dictionary];
    rec[@"name"] = @(name);
    rec[@"verdict"] = @(verdict);
    for (NSUInteger i = 0; i + 1 < kv.count; i += 2) {
        NSString *k = kv[i];
        id v = kv[i + 1];
        NSString *s = [v isKindOfClass:[NSString class]] ? v : [v description];
        // values with spaces are quoted so a rule can match key="..."
        if ([s rangeOfString:@" "].location != NSNotFound || s.length == 0) {
            [line appendFormat:@" %@=\"%@\"", k, s];
        } else {
            [line appendFormat:@" %@=%@", k, s];
        }
        rec[k] = v;
    }
    say("step %s %s%s", name, verdict, line.UTF8String);
    [gSteps addObject:rec];
    if (!strcmp(verdict, "PASS")) gPasses++;
    else if (!strcmp(verdict, "FAIL")) gFails++;
}

static NSString *hex64(uint64_t v) { return [NSString stringWithFormat:@"0x%llx", (unsigned long long)v]; }

static NSString *errstr(NSError *e)
{
    if (!e) return @"none";
    return [NSString stringWithFormat:@"%@:%ld:%@", e.domain, (long)e.code, e.localizedDescription ?: @""];
}

static id guarded(id obj, SEL sel, id (^get)(void))
{
    if (![obj respondsToSelector:sel]) return @"(not implemented)";
    @try {
        id v = get();
        return v ?: @"(nil)";
    } @catch (NSException *x) {
        return [NSString stringWithFormat:@"(exception %@)", x.name];
    }
}

static id<MTLDevice> step_device(void)
{
    arm("device", gTimeout);
    id<MTLDevice> dev = MTLCreateSystemDefaultDevice();
    NSArray<id<MTLDevice>> *all = MTLCopyAllDevices();
    disarm();
    NSMutableArray *names = [NSMutableArray array];
    for (id<MTLDevice> d in all) [names addObject:[NSString stringWithFormat:@"%@<%@>", d.name, NSStringFromClass([d class])]];
    // the GPU bundle images in this process (which plug-in Metal loaded)
    NSMutableArray *gpu = [NSMutableArray array];
    for (uint32_t i = 0; i < _dyld_image_count(); i++) {
        const char *p = _dyld_get_image_name(i);
        if (p && (strstr(p, "GPUBundles") || strstr(p, "AdrenoMetal") || strstr(p, ".bundle/Contents/MacOS/"))) {
            [gpu addObject:@(p)];
        }
    }
    for (NSString *p in gpu) say("image %s", p.UTF8String);
    if (!dev) {
        step("device", "FAIL", @[@"device", @"nil", @"all", @(all.count), @"all_names", [names componentsJoinedByString:@","],
                                  @"gpu_images", @(gpu.count)]);
        return nil;
    }
    Class cls = object_getClass(dev);
    const char *img = class_getImageName(cls);
    NSString *bundle = [[NSBundle bundleForClass:cls] bundlePath] ?: @"(none)";
    id arch = guarded(dev, @selector(architecture), ^id { return dev.architecture.name; });
    id unified = guarded(dev, @selector(hasUnifiedMemory), ^id { return @(dev.hasUnifiedMemory); });
    id maxbuf = guarded(dev, @selector(maxBufferLength), ^id { return @(dev.maxBufferLength); });
    id wset = guarded(dev, @selector(recommendedMaxWorkingSetSize), ^id { return @(dev.recommendedMaxWorkingSetSize); });
    id tg = guarded(dev, @selector(maxThreadsPerThreadgroup), ^id {
        MTLSize s = dev.maxThreadsPerThreadgroup;
        return [NSString stringWithFormat:@"%lux%lux%lu", (unsigned long)s.width, (unsigned long)s.height, (unsigned long)s.depth];
    });
    id lowp = guarded(dev, @selector(isLowPower), ^id { return @([dev isLowPower]); });
    id headless = guarded(dev, @selector(isHeadless), ^id { return @([dev isHeadless]); });
    id fam = guarded(dev, @selector(supportsFamily:), ^id {
        return [NSString stringWithFormat:@"apple7:%d,apple8:%d,common3:%d,metal3:%d", [dev supportsFamily:MTLGPUFamilyApple7],
                [dev supportsFamily:MTLGPUFamilyApple8], [dev supportsFamily:MTLGPUFamilyCommon3],
                [dev supportsFamily:MTLGPUFamilyMetal3]];
    });
    step("device", "PASS", @[@"name", dev.name ?: @"(nil)", @"class", NSStringFromClass(cls), @"registryID", hex64(dev.registryID),
                              @"image", img ? @(img) : @"(none)", @"bundle", bundle, @"arch", arch, @"unified", unified,
                              @"maxBufferLength", maxbuf, @"workingSet", wset, @"maxThreadsPerThreadgroup", tg,
                              @"lowPower", lowp, @"headless", headless, @"families", fam, @"all", @(all.count),
                              @"all_names", [names componentsJoinedByString:@","], @"gpu_images", @(gpu.count)]);
    return dev;
}

static const NSUInteger kLen = 1u << 20;

static uint32_t pat(uint32_t i) { return (i * 2654435761u) ^ 0x5a5a1234u; }

static id<MTLBuffer> step_buffer(id<MTLDevice> dev)
{
    arm("buffer", gTimeout);
    id<MTLBuffer> b = [dev newBufferWithLength:kLen options:MTLResourceStorageModeShared];
    if (!b || !b.contents) {
        disarm();
        step("buffer", "FAIL", @[@"buffer", b ? @"no contents" : @"nil"]);
        return nil;
    }
    uint32_t *p = (uint32_t *)b.contents;
    for (uint32_t i = 0; i < kLen / 4; i++) p[i] = pat(i);
    NSUInteger bad = 0;
    for (uint32_t i = 0; i < kLen / 4; i++) bad += p[i] != pat(i);
    disarm();
    step("buffer", bad ? "FAIL" : "PASS", @[@"bytes", @(b.length), @"gpuAddress",
                                             guarded(b, @selector(gpuAddress), ^id { return hex64(b.gpuAddress); }),
                                             @"mismatched_words", @(bad)]);
    return b;
}

static NSString *cbstatus(id<MTLCommandBuffer> cb)
{
    switch (cb.status) {
    case MTLCommandBufferStatusNotEnqueued: return @"not-enqueued";
    case MTLCommandBufferStatusEnqueued: return @"enqueued";
    case MTLCommandBufferStatusCommitted: return @"committed";
    case MTLCommandBufferStatusScheduled: return @"scheduled";
    case MTLCommandBufferStatusCompleted: return @"completed";
    case MTLCommandBufferStatusError: return @"error";
    }
    return @"unknown";
}

static NSNumber *gpu_ms(id<MTLCommandBuffer> cb)
{
    double a = 0, b = 0;
    @try {
        a = cb.GPUStartTime;
        b = cb.GPUEndTime;
    } @catch (NSException *x) {
        return @(-1);
    }
    return @((b - a) * 1000.0);
}

static void step_blit(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLBuffer> src)
{
    arm("blit", gTimeout);
    id<MTLBuffer> fill = [dev newBufferWithLength:kLen options:MTLResourceStorageModeShared];
    id<MTLBuffer> copy = [dev newBufferWithLength:kLen options:MTLResourceStorageModeShared];
    if (!fill || !copy || !q) {
        disarm();
        step("blit", "FAIL", @[@"setup", !q ? @"no queue" : @"no buffers"]);
        return;
    }
    memset(fill.contents, 0, kLen);
    memset(copy.contents, 0, kLen);
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
    [be fillBuffer:fill range:NSMakeRange(0, kLen) value:0xA5];
    [be copyFromBuffer:src sourceOffset:0 toBuffer:copy destinationOffset:0 size:kLen];
    [be endEncoding];
    double t0 = now_s();
    [cb commit];
    [cb waitUntilCompleted];
    double wall = (now_s() - t0) * 1000.0;
    disarm();
    const uint8_t *f = (const uint8_t *)fill.contents;
    const uint32_t *c = (const uint32_t *)copy.contents;
    NSUInteger badf = 0, badc = 0;
    long firstc = -1;
    for (NSUInteger i = 0; i < kLen; i++) badf += f[i] != 0xA5;
    for (uint32_t i = 0; i < kLen / 4; i++) {
        if (c[i] != pat(i)) {
            if (firstc < 0) firstc = i;
            badc++;
        }
    }
    BOOL ok = cb.status == MTLCommandBufferStatusCompleted && !cb.error && !badf && !badc;
    step("blit", ok ? "PASS" : "FAIL", @[@"status", cbstatus(cb), @"error", errstr(cb.error), @"fill_bad_bytes", @(badf),
                                          @"copy_bad_words", @(badc), @"copy_first_bad", @(firstc),
                                          @"copy_word0", hex64(c[0]), @"wall_ms", @(wall), @"gpu_ms", gpu_ms(cb)]);
}

static NSString *const kSource =
    @"#include <metal_stdlib>\n"
     "using namespace metal;\n"
     "kernel void m5k(device const uint *in [[buffer(0)]], device uint *out [[buffer(1)]],\n"
     "                constant uint &k [[buffer(2)]], uint i [[thread_position_in_grid]])\n"
     "{\n"
     "    out[i] = in[i] * 3u + k + i;\n"
     "}\n";

static id<MTLComputePipelineState> gPipe;

static void step_compute(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLBuffer> in)
{
    arm("compute", 2 * gTimeout);
    NSError *e = nil;
    double t0 = now_s();
    id<MTLLibrary> lib = [dev newLibraryWithSource:kSource options:nil error:&e];
    double tlib = (now_s() - t0) * 1000.0;
    if (!lib) {
        disarm();
        step("compute", "FAIL", @[@"stage", @"newLibraryWithSource", @"error", errstr(e), @"ms", @(tlib)]);
        return;
    }
    id<MTLFunction> fn = [lib newFunctionWithName:@"m5k"];
    if (!fn) {
        disarm();
        step("compute", "FAIL", @[@"stage", @"newFunctionWithName", @"functions", [lib.functionNames componentsJoinedByString:@","]]);
        return;
    }
    t0 = now_s();
    gPipe = [dev newComputePipelineStateWithFunction:fn error:&e];
    double tpipe = (now_s() - t0) * 1000.0;
    if (!gPipe) {
        disarm();
        step("compute", "FAIL", @[@"stage", @"newComputePipelineState", @"error", errstr(e), @"lib_ms", @(tlib)]);
        return;
    }
    NSUInteger tg = MIN((NSUInteger)64, gPipe.maxTotalThreadsPerThreadgroup);
    NSUInteger n = (65536 / tg) * tg;
    id<MTLBuffer> out = [dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared];
    memset(out.contents, 0, n * 4);
    uint32_t k = 7;
    id<MTLCommandBuffer> cb = [q commandBuffer];
    id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
    [ce setComputePipelineState:gPipe];
    [ce setBuffer:in offset:0 atIndex:0];
    [ce setBuffer:out offset:0 atIndex:1];
    [ce setBytes:&k length:sizeof(k) atIndex:2];
    [ce dispatchThreadgroups:MTLSizeMake(n / tg, 1, 1) threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
    [ce endEncoding];
    t0 = now_s();
    [cb commit];
    [cb waitUntilCompleted];
    double wall = (now_s() - t0) * 1000.0;
    disarm();
    const uint32_t *o = (const uint32_t *)out.contents;
    NSUInteger bad = 0;
    long first = -1;
    for (uint32_t i = 0; i < n; i++) {
        if (o[i] != pat(i) * 3u + k + i) {
            if (first < 0) first = i;
            bad++;
        }
    }
    BOOL ok = cb.status == MTLCommandBufferStatusCompleted && !cb.error && !bad;
    step("compute", ok ? "PASS" : "FAIL", @[@"status", cbstatus(cb), @"error", errstr(cb.error), @"threads", @(n),
                                             @"threadgroup", @(tg), @"bad_words", @(bad), @"first_bad", @(first),
                                             @"out0", hex64(o[0]), @"want0", hex64(pat(0) * 3u + k), @"lib_ms", @(tlib),
                                             @"pipe_ms", @(tpipe), @"wall_ms", @(wall), @"gpu_ms", gpu_ms(cb)]);
}

// m5c: what the bad words hold. For each bad word: its round r if it equals pat(i)*3+r+i for some r < rounds
// (stale data of an earlier round), zero, or other. Index range, first bad index / value, 64-B lines touched.
static NSArray *bad_detail(const uint32_t *c, NSUInteger n, uint32_t want_round, uint32_t rounds)
{
    NSUInteger bad = 0, zero = 0, other = 0, lines = 0;
    long first = -1, last = -1, lastLine = -1;
    uint32_t firstVal = 0;
    NSUInteger byRound[64] = {0};
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t want = pat(i) * 3u + want_round + i;
        if (c[i] == want) continue;
        bad++;
        if (first < 0) { first = i; firstVal = c[i]; }
        last = i;
        if ((long)(i / 16) != lastLine) { lines++; lastLine = i / 16; }
        const uint32_t r = c[i] - (pat(i) * 3u + i);   // the k the word was written with
        if (c[i] == 0) zero++;
        else if (r < rounds && r < 64) byRound[r]++;
        else other++;
    }
    NSMutableString *rs = [NSMutableString string];
    for (uint32_t r = 0; r < rounds && r < 64; r++) {
        if (byRound[r]) [rs appendFormat:@"%s%u:%lu", rs.length ? "," : "", r, (unsigned long)byRound[r]];
    }
    return @[@"bad_words", @(bad), @"first_bad", @(first), @"last_bad", @(last), @"first_bad_value", hex64(firstVal),
             @"bad_lines64", @(lines), @"bad_zero", @(zero), @"bad_other", @(other),
             @"bad_rounds", rs.length ? rs : @"none"];
}

// m5c variants of the queue step (same shader, same buffers):
//   mode 0 "queue"        32 CBs back to back, compute then blit copy in each (m5b's step)
//   mode 1 "queue-one"    1 CB: compute (k = 31) then blit copy  -> the in-CB compute -> CP_MEMCPY hazard alone
//   mode 2 "queue-split"  32 rounds, compute and copy in separate CBs  -> no in-CB hazard, cross-submission only
//   mode 3 "queue-serial" mode 0 but waitUntilCompleted after every CB  -> no CPU-side overlap between CBs
static void step_queue_mode(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLBuffer> in, int mode);
static void step_queue(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLBuffer> in)
{
    step_queue_mode(dev, q, in, 0);
    step_queue_mode(dev, q, in, 1);
    step_queue_mode(dev, q, in, 2);
    step_queue_mode(dev, q, in, 3);
}

static void step_queue_mode(id<MTLDevice> dev, id<MTLCommandQueue> q, id<MTLBuffer> in, int mode)
{
    static const char *names[] = {"queue", "queue-one", "queue-split", "queue-serial"};
    const char *name = names[mode];
    if (!gPipe) {
        step(name, "SKIP", @[@"why", @"no compute pipeline"]);
        return;
    }
    arm(name, 2 * gTimeout);
    const NSUInteger tg = MIN((NSUInteger)64, gPipe.maxTotalThreadsPerThreadgroup), n = (65536 / tg) * tg;
    const NSUInteger rounds = (mode == 1) ? 1 : 32;
    id<MTLBuffer> out = [dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared];
    id<MTLBuffer> copy = [dev newBufferWithLength:n * 4 options:MTLResourceStorageModeShared];
    memset(copy.contents, 0, n * 4);
    NSMutableArray<id<MTLCommandBuffer>> *cbs = [NSMutableArray array];
    double t0 = now_s();
    for (uint32_t r = 0; r < rounds; r++) {
        const uint32_t k = (mode == 1) ? 31u : r;
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder];
        [ce setComputePipelineState:gPipe];
        [ce setBuffer:in offset:0 atIndex:0];
        [ce setBuffer:out offset:0 atIndex:1];
        [ce setBytes:&k length:sizeof(k) atIndex:2];
        [ce dispatchThreadgroups:MTLSizeMake(n / tg, 1, 1) threadsPerThreadgroup:MTLSizeMake(tg, 1, 1)];
        [ce endEncoding];
        if (mode == 2) {   // the copy in its own command buffer, after the compute one on the same queue
            [cb commit];
            [cbs addObject:cb];
            cb = [q commandBuffer];
        }
        id<MTLBlitCommandEncoder> be = [cb blitCommandEncoder];
        [be copyFromBuffer:out sourceOffset:0 toBuffer:copy destinationOffset:0 size:n * 4];
        [be endEncoding];
        [cb commit];
        [cbs addObject:cb];
        if (mode == 3) [cb waitUntilCompleted];
    }
    [cbs.lastObject waitUntilCompleted];
    double wall = (now_s() - t0) * 1000.0;
    for (id<MTLCommandBuffer> cb in cbs) [cb waitUntilCompleted];
    disarm();
    NSUInteger done = 0, errs = 0;
    NSString *firstErr = @"none";
    for (id<MTLCommandBuffer> cb in cbs) {
        done += cb.status == MTLCommandBufferStatusCompleted;
        if (cb.error) {
            if (!errs) firstErr = errstr(cb.error);
            errs++;
        }
    }
    const uint32_t want_round = (mode == 1) ? 31u : (uint32_t)rounds - 1;
    // the copy, and `out` itself (the GPU wrote it last in the final compute: tells a stale copy from bad compute)
    NSArray *dc = bad_detail((const uint32_t *)copy.contents, n, want_round, 32);
    NSArray *dout = bad_detail((const uint32_t *)out.contents, n, want_round, 32);
    const NSUInteger bad = [dc[1] unsignedIntegerValue];
    BOOL ok = done == cbs.count && !errs && !bad;
    NSMutableArray *kv = [@[@"command_buffers", @(cbs.count), @"completed", @(done), @"errors", @(errs),
                            @"first_error", firstErr, @"last_bad_words", @(bad), @"wall_ms", @(wall)] mutableCopy];
    for (NSUInteger i = 2; i + 1 < dc.count; i += 2) {   // copy_* keys (bad_words is last_bad_words above)
        [kv addObject:[@"copy_" stringByAppendingString:dc[i]]];
        [kv addObject:dc[i + 1]];
    }
    [kv addObject:@"out_bad_words"];
    [kv addObject:dout[1]];
    [kv addObject:@"out_bad_rounds"];
    [kv addObject:dout[dout.count - 1]];
    step(name, ok ? "PASS" : "FAIL", kv);
}

// ---- window: a CAMetalLayer that WindowServer composes
@interface M5Window : NSObject
@property(nonatomic, strong) id<MTLDevice> dev;
@property(nonatomic, strong) id<MTLCommandQueue> q;
@property(nonatomic, strong) NSWindow *win;
@property(nonatomic, strong) CAMetalLayer *layer;
@property(nonatomic) double seconds, t0;
@property(nonatomic) NSUInteger frames, nilDrawables;
@property(nonatomic, strong) NSString *surface;
@end

// m5c: presented handler calls and presentedTime > 0 counted apart (m5b counted only the latter: 0), plus a
// pixel check of the drawable's IOSurface after the GPU completed (every 15th frame, centre pixel vs the clear).
static _Atomic NSUInteger gCompleted, gPresented, gPresentCalls, gErrors, gPixChecked, gPixOk;
static _Atomic uint32_t gLastPixel, gLastWant;

@implementation M5Window
- (void)start
{
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    self.win = [[NSWindow alloc] initWithContentRect:NSMakeRect(120, 160, 640, 400)
                                           styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                             backing:NSBackingStoreBuffered
                                               defer:NO];
    self.win.title = @"nmm5: NativeMetal (NMAdrenoMetal) M5";
    self.win.releasedWhenClosed = NO;
    self.layer = [CAMetalLayer layer];
    self.layer.device = self.dev;
    self.layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
    self.layer.framebufferOnly = YES;
    CGFloat scale = self.win.backingScaleFactor > 0 ? self.win.backingScaleFactor : 1;
    self.layer.contentsScale = scale;
    self.layer.drawableSize = CGSizeMake(640 * scale, 400 * scale);
    NSView *v = self.win.contentView;
    v.layer = self.layer;
    v.wantsLayer = YES;
    self.surface = @"(no drawable yet)";
    [self.win makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
    say("window shown: windowNumber %ld, drawable %.0fx%.0f, scale %.1f", (long)self.win.windowNumber,
        self.layer.drawableSize.width, self.layer.drawableSize.height, scale);
    self.t0 = now_s();
    [NSTimer scheduledTimerWithTimeInterval:1.0 / 30 target:self selector:@selector(frame:) userInfo:nil repeats:YES];
    [NSTimer scheduledTimerWithTimeInterval:self.seconds target:self selector:@selector(stop:) userInfo:nil repeats:NO];
    [NSApp run];
}

- (void)frame:(NSTimer *)t
{
    (void)t;
    id<CAMetalDrawable> d = [self.layer nextDrawable];
    self.frames++;
    if (!d) {
        self.nilDrawables++;
        return;
    }
    if (self.frames == 1 || [self.surface hasPrefix:@"(no"]) {
        IOSurfaceRef s = d.texture.iosurface;
        self.surface = s ? [NSString stringWithFormat:@"0x%x:%zux%zu", IOSurfaceGetID(s), IOSurfaceGetWidth(s), IOSurfaceGetHeight(s)]
                         : @"(texture has no IOSurface)";
    }
    double ph = fmod(now_s() - self.t0, 3.0) / 3.0;
    MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
    rp.colorAttachments[0].texture = d.texture;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear;
    rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    rp.colorAttachments[0].clearColor = MTLClearColorMake(ph, 0.35, 1.0 - ph, 1.0);
    id<MTLCommandBuffer> cb = [self.q commandBuffer];
    id<MTLRenderCommandEncoder> re = [cb renderCommandEncoderWithDescriptor:rp];
    [re endEncoding];
    [d addPresentedHandler:^(id<MTLDrawable> dd) {
        atomic_fetch_add(&gPresentCalls, 1);
        if (dd.presentedTime > 0) atomic_fetch_add(&gPresented, 1);
    }];
    [cb presentDrawable:d];
    // expected BGRA8 bytes of the clear colour (B = 1 - ph, G = 0.35, R = ph, A = 1), +-2 per channel
    const uint32_t wb = (uint32_t)lround((1.0 - ph) * 255.0), wg = (uint32_t)lround(0.35 * 255.0),
                   wr = (uint32_t)lround(ph * 255.0);
    const uint32_t want = wb | (wg << 8) | (wr << 16) | (0xffu << 24);
    IOSurfaceRef surf = (self.frames % 15 == 0) ? d.texture.iosurface : NULL;
    if (surf) CFRetain(surf);
    [cb addCompletedHandler:^(id<MTLCommandBuffer> c) {
        atomic_fetch_add(&gCompleted, 1);
        if (c.error) atomic_fetch_add(&gErrors, 1);
        if (!surf) return;
        if (IOSurfaceLock(surf, kIOSurfaceLockReadOnly, NULL) == kIOReturnSuccess) {
            const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddress(surf);
            const size_t w = IOSurfaceGetWidth(surf), h = IOSurfaceGetHeight(surf), bpr = IOSurfaceGetBytesPerRow(surf);
            uint32_t px = 0;
            if (base && w && h) memcpy(&px, base + (h / 2) * bpr + (w / 2) * 4, 4);
            IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, NULL);
            BOOL okp = YES;
            for (int s = 0; s < 32; s += 8) {
                const int a = (int)((px >> s) & 0xff), b = (int)((want >> s) & 0xff);
                if (a - b > 2 || b - a > 2) okp = NO;
            }
            atomic_fetch_add(&gPixChecked, 1);
            if (okp) atomic_fetch_add(&gPixOk, 1);
            atomic_store(&gLastPixel, px);
            atomic_store(&gLastWant, want);
        }
        CFRelease(surf);
    }];
    [cb commit];
}

- (void)stop:(NSTimer *)t
{
    (void)t;
    NSString *onscreen = @"unknown";
    CFArrayRef info = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, (CGWindowID)self.win.windowNumber);
    if (info && CFArrayGetCount(info) > 0) {
        NSDictionary *w = ((__bridge NSArray *)info)[0];
        onscreen = [w[(__bridge NSString *)kCGWindowIsOnscreen] boolValue] ? @"yes" : @"no";
    }
    if (info) CFRelease(info);
    NSUInteger done = atomic_load(&gCompleted), shown = atomic_load(&gPresented), errs = atomic_load(&gErrors);
    NSUInteger calls = atomic_load(&gPresentCalls), pixN = atomic_load(&gPixChecked), pixOk = atomic_load(&gPixOk);
    // PASS: frames complete, no errors, CoreAnimation called the presented handlers, and the IOSurface holds the
    // clear colour. presentedTime > 0 ("presented") is reported but not required (m5b: 0 while the display
    // driver's accepted swaps rose about one per frame).
    BOOL ok = done >= (NSUInteger)(self.seconds * 10) && !errs && calls > 0 && pixN > 0 && pixOk == pixN;
    step("window", ok ? "PASS" : "FAIL", @[@"seconds", @(self.seconds), @"frames", @(self.frames),
                                            @"nil_drawables", @(self.nilDrawables), @"completed", @(done),
                                            @"presented", @(shown), @"presented_calls", @(calls), @"errors", @(errs),
                                            @"pixel_checked", @(pixN), @"pixel_ok", @(pixOk),
                                            @"last_pixel", hex64(atomic_load(&gLastPixel)),
                                            @"last_want", hex64(atomic_load(&gLastWant)), @"surface", self.surface,
                                            @"windowNumber", @(self.win.windowNumber), @"onscreen", onscreen]);
    disarm();
    finish(gFails ? 1 : 0);
}
@end

int main(int argc, char **argv)
{
    @autoreleasepool {
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        gTicksPerSec = 1e9 * (double)tb.denom / (double)tb.numer;
        gSteps = [NSMutableArray array];
        double window = 0;
        BOOL compute = YES;
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--window") && i + 1 < argc) window = atof(argv[++i]);
            else if (!strcmp(argv[i], "--timeout") && i + 1 < argc) gTimeout = atof(argv[++i]);
            else if (!strcmp(argv[i], "--json") && i + 1 < argc) gJsonPath = @(argv[++i]);
            else if (!strcmp(argv[i], "--no-compute")) compute = NO;
            else {
                fprintf(stderr, "usage: nmm5 [--window SECONDS] [--no-compute] [--timeout SECONDS] [--json PATH]\n");
                return 2;
            }
        }
        if (!(gTimeout > 0)) gTimeout = 30;
        pthread_t th;
        pthread_create(&th, NULL, watchdog, NULL);
        pthread_detach(th);
        NSProcessInfo *pi = [NSProcessInfo processInfo];
        say("start: pid %d, name %s, uid %d, os %s, window %.0f s", getpid(), getprogname(), getuid(),
            pi.operatingSystemVersionString.UTF8String, window);
        id<MTLDevice> dev = step_device();
        if (!dev) finish(3);
        id<MTLBuffer> in = step_buffer(dev);
        arm("queue-make", gTimeout);
        id<MTLCommandQueue> q = [dev newCommandQueue];
        disarm();
        if (in) step_blit(dev, q, in);
        else step("blit", "SKIP", @[@"why", @"no buffer"]);
        if (compute && in && q) {
            step_compute(dev, q, in);
            step_queue(dev, q, in);
        } else {
            step("compute", "SKIP", @[@"why", compute ? @"no buffer / queue" : @"--no-compute"]);
        }
        if (window > 0) {
            arm("window", window + 30);
            M5Window *w = [M5Window new];
            w.dev = dev;
            w.q = q ?: [dev newCommandQueue];
            w.seconds = window;
            [w start];   // ends the process from its stop timer
        }
        finish(gFails ? 1 : 0);
    }
    return 0;
}
