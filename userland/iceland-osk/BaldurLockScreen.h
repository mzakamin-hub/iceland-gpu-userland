// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurLockScreen.h: Liquid Glass Touch Lock Screen (4-digit PIN + 9-dot Pattern +
// System Password OpenDirectory fallback) and Touch Unlock Setup Sheet for baldur-osk.
//
// Performance contract:
//   - Zero idle CPU when unlocked: lock window, timer, and cached blurred wallpaper are
//     lazily allocated ONLY while locked and torn down (nil) immediately on unlock.
//   - Zero live full-screen NSVisualEffectView: wallpaper blur is rendered once via
//     CoreImage CIGaussianBlur into a static bitmap backdrop.
#pragma once

#import "BaldurGlassCommon.h"
#import <CoreImage/CoreImage.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <time.h>

// -----------------------------------------------------------------------------
// Dynamic OpenDirectory Protocols (zero extra -framework link flags required)
// -----------------------------------------------------------------------------
@protocol BaldurODRecordProto <NSObject>
- (BOOL)verifyPassword:(NSString *)inPassword error:(NSError **)outError;
@end

@protocol BaldurODNodeProto <NSObject>
+ (id)nodeWithSession:(id)inSession type:(uint32_t)inType error:(NSError **)outError;
- (id<BaldurODRecordProto>)recordWithRecordType:(NSString *)inRecordType
                                           name:(NSString *)inRecordName
                                     attributes:(id)inAttributes
                                          error:(NSError **)outError;
@end

@protocol BaldurODSessionProto <NSObject>
+ (id)defaultSession;
@end

static inline BOOL baldurVerifySystemPasswordSync(NSString *password, NSString * __autoreleasing *errOut) {
    if (!password) {
        if (errOut) *errOut = @"Password cannot be empty";
        return NO;
    }
    NSString *user = NSUserName();
    if (!user.length) {
        if (errOut) *errOut = @"Unable to determine current user";
        return NO;
    }

    static void *odHandle = NULL;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        odHandle = dlopen("/System/Library/Frameworks/OpenDirectory.framework/OpenDirectory", RTLD_LAZY);
    });

    if (odHandle) {
        Class sessCls = NSClassFromString(@"ODSession");
        Class nodeCls = NSClassFromString(@"ODNode");
        if (sessCls && nodeCls) {
            NSError *err = nil;
            id session = [(id<BaldurODSessionProto>)sessCls defaultSession];
            // kODNodeTypeLocalNodes = 0x2200
            id<BaldurODNodeProto> node = [(id<BaldurODNodeProto>)nodeCls nodeWithSession:session
                                                                                    type:0x2200u
                                                                                   error:&err];
            if (node) {
                NSString *recType = @"dsRecTypeStandard:Users";
                const CFStringRef *sym = (const CFStringRef *)dlsym(odHandle, "kODRecordTypeUsers");
                if (sym && *sym) recType = (__bridge NSString *)(*sym);
                id<BaldurODRecordProto> rec = [node recordWithRecordType:recType
                                                                    name:user
                                                              attributes:nil
                                                                   error:&err];
                if (rec) {
                    BOOL ok = [rec verifyPassword:password error:&err];
                    if (!ok && errOut) *errOut = @"Incorrect system password";
                    return ok;
                }
            }
        }
    }

    // Safe fallback if OpenDirectory is unavailable in a minimal session
    NSTask *task = [[NSTask alloc] init];
    task.executableURL = [NSURL fileURLWithPath:@"/usr/bin/dscl"];
    task.arguments = @[ @"/Local/Default", @"-authonly", user, password ];
    task.standardOutput = [NSFileHandle fileHandleWithNullDevice];
    task.standardError = [NSFileHandle fileHandleWithNullDevice];
    NSError *launchErr = nil;
    if (![task launchAndReturnError:&launchErr]) {
        if (errOut) *errOut = @"Authentication service unavailable";
        return NO;
    }
    [task waitUntilExit];
    BOOL ok = (task.terminationStatus == 0);
    if (!ok && errOut) *errOut = @"Incorrect system password";
    return ok;
}

// -----------------------------------------------------------------------------
// Unlock Vault & Progressive Anti-Bruteforce Store (PBKDF2-HMAC-SHA256)
// -----------------------------------------------------------------------------
static const uint32_t kBaldurPbkdf2Iterations = 100000u;

@interface BaldurUnlockStore : NSObject
@property (nonatomic, assign) BOOL enabled;
@property (nonatomic, assign) BOOL pinEnabled;
@property (nonatomic, assign) NSInteger pinLength;
@property (nonatomic, assign) BOOL patternEnabled;
@property (nonatomic, copy) NSString *defaultMode;   // @"pin" or @"pattern"
@property (nonatomic, copy) NSString *handedness;    // @"left", @"center", @"right"
@property (nonatomic, assign) BOOL hidePattern;
@property (nonatomic, assign) BOOL lockOnWake;
@property (nonatomic, readonly) BOOL hasConfiguredUnlock;
- (void)load;
- (void)save;
- (NSString *)summarySubtitle;
- (BOOL)setPin:(NSString *)pin;
- (void)clearPin;
- (BOOL)setPatternString:(NSString *)pattern;
- (void)clearPattern;
- (BaldurLockoutDecision)currentLockoutDecision;
- (BOOL)verifyPin:(NSString *)pin decisionOut:(BaldurLockoutDecision *)dOut;
- (BOOL)verifyPatternString:(NSString *)pattern decisionOut:(BaldurLockoutDecision *)dOut;
- (void)verifySystemPassword:(NSString *)password completion:(void (^)(BOOL ok, NSString *errMsg))completion;
@end

@implementation BaldurUnlockStore {
    NSString *_pinSaltHex;
    NSString *_pinHashHex;
    NSString *_patternSaltHex;
    NSString *_patternHashHex;
    BaldurLockoutState _lockout;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _pinLength = 4;
        _defaultMode = @"pin";
        _handedness = @"right";
        _hidePattern = NO;
        _lockOnWake = YES;
        memset(&_lockout, 0, sizeof(_lockout));
        [self load];
    }
    return self;
}

- (NSString *)vaultDir {
    NSString *home = NSHomeDirectory();
    return [home stringByAppendingPathComponent:@"Library/Application Support/org.baldur.osk"];
}

- (NSString *)vaultPath {
    return [[self vaultDir] stringByAppendingPathComponent:@"unlock.json"];
}

- (BOOL)hasConfiguredUnlock {
    return (_pinEnabled && _pinHashHex.length == 64) || (_patternEnabled && _patternHashHex.length == 64);
}

- (NSString *)summarySubtitle {
    if (!self.hasConfiguredUnlock) return @"Not Set · Tap to Configure PIN / Pattern";
    NSString *modes = nil;
    if (_pinEnabled && _patternEnabled) {
        modes = [NSString stringWithFormat:@"%ld-Digit PIN · 9-Pt Pattern", (long)_pinLength];
    } else if (_pinEnabled) {
        modes = [NSString stringWithFormat:@"%ld-Digit PIN", (long)_pinLength];
    } else {
        modes = @"9-Pt Pattern";
    }
    return _enabled
        ? [NSString stringWithFormat:@"Enabled · %@", modes]
        : [NSString stringWithFormat:@"Paused · %@", modes];
}

- (void)load {
    NSData *data = [NSData dataWithContentsOfFile:[self vaultPath]];
    if (!data) return;
    id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![obj isKindOfClass:[NSDictionary class]]) return;
    NSDictionary *d = (NSDictionary *)obj;
    _enabled = [d[@"enabled"] boolValue];
    _pinEnabled = [d[@"pinEnabled"] boolValue];
    NSInteger pl = [d[@"pinLength"] integerValue];
    _pinLength = (pl >= 4 && pl <= 8) ? pl : 4;
    _pinSaltHex = [d[@"pinSaltHex"] isKindOfClass:[NSString class]] ? d[@"pinSaltHex"] : nil;
    _pinHashHex = [d[@"pinHashHex"] isKindOfClass:[NSString class]] ? d[@"pinHashHex"] : nil;
    _patternEnabled = [d[@"patternEnabled"] boolValue];
    _patternSaltHex = [d[@"patternSaltHex"] isKindOfClass:[NSString class]] ? d[@"patternSaltHex"] : nil;
    _patternHashHex = [d[@"patternHashHex"] isKindOfClass:[NSString class]] ? d[@"patternHashHex"] : nil;
    NSString *dm = [d[@"defaultMode"] isKindOfClass:[NSString class]] ? d[@"defaultMode"] : @"pin";
    _defaultMode = ([dm isEqualToString:@"pattern"]) ? @"pattern" : @"pin";
    NSString *hd = [d[@"handedness"] isKindOfClass:[NSString class]] ? d[@"handedness"] : @"right";
    if ([hd isEqualToString:@"left"] || [hd isEqualToString:@"center"] || [hd isEqualToString:@"right"]) {
        _handedness = hd;
    } else {
        _handedness = @"right";
    }
    _hidePattern = [d[@"hidePattern"] boolValue];
    _lockOnWake = (d[@"lockOnWake"] != nil) ? [d[@"lockOnWake"] boolValue] : YES;
    _lockout.failCount = (uint32_t)[d[@"failCount"] unsignedIntegerValue];
    _lockout.cooldownUntil = [d[@"cooldownUntil"] longLongValue];
    _lockout.forceNativePassword = [d[@"forceNativePassword"] boolValue];
    if (_pinSaltHex.length != 32 || _pinHashHex.length != 64) _pinEnabled = NO;
    if (_patternSaltHex.length != 32 || _patternHashHex.length != 64) _patternEnabled = NO;
    if (!self.hasConfiguredUnlock) _enabled = NO;
}

- (void)save {
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *dir = [self vaultDir];
    [fm createDirectoryAtPath:dir
  withIntermediateDirectories:YES
                   attributes:@{ NSFilePosixPermissions: @(0700) }
                        error:nil];
    NSMutableDictionary *d = [NSMutableDictionary dictionary];
    d[@"version"] = @(1);
    d[@"enabled"] = @(_enabled);
    d[@"pinEnabled"] = @(_pinEnabled);
    d[@"pinLength"] = @(_pinLength);
    if (_pinSaltHex) d[@"pinSaltHex"] = _pinSaltHex;
    if (_pinHashHex) d[@"pinHashHex"] = _pinHashHex;
    d[@"patternEnabled"] = @(_patternEnabled);
    if (_patternSaltHex) d[@"patternSaltHex"] = _patternSaltHex;
    if (_patternHashHex) d[@"patternHashHex"] = _patternHashHex;
    d[@"defaultMode"] = _defaultMode ?: @"pin";
    d[@"handedness"] = _handedness ?: @"right";
    d[@"hidePattern"] = @(_hidePattern);
    d[@"lockOnWake"] = @(_lockOnWake);
    d[@"failCount"] = @(_lockout.failCount);
    d[@"cooldownUntil"] = @(_lockout.cooldownUntil);
    d[@"forceNativePassword"] = @(_lockout.forceNativePassword);

    NSData *json = [NSJSONSerialization dataWithJSONObject:d options:NSJSONWritingPrettyPrinted error:nil];
    if (!json) return;
    NSString *path = [self vaultPath];
    if ([json writeToFile:path atomically:YES]) {
        [fm setAttributes:@{ NSFilePosixPermissions: @(0600) } ofItemAtPath:path error:nil];
    }
}

- (BOOL)hashSecret:(NSString *)secret saltHexOut:(NSString **)saltOut hashHexOut:(NSString **)hashOut {
    NSData *utf8 = [secret dataUsingEncoding:NSUTF8StringEncoding];
    if (!utf8.length) return NO;
    uint8_t salt[16];
    arc4random_buf(salt, sizeof(salt));
    uint8_t digest[32];
    baldur_pbkdf2_sha256((const uint8_t *)utf8.bytes, utf8.length, salt, sizeof(salt),
                         kBaldurPbkdf2Iterations, digest);
    char sHex[33], hHex[65];
    baldur_hex_encode(salt, sizeof(salt), sHex);
    baldur_hex_encode(digest, sizeof(digest), hHex);
    baldur_secure_zero(salt, sizeof(salt));
    baldur_secure_zero(digest, sizeof(digest));
    if (saltOut) *saltOut = [NSString stringWithUTF8String:sHex];
    if (hashOut) *hashOut = [NSString stringWithUTF8String:hHex];
    baldur_secure_zero(sHex, sizeof(sHex));
    baldur_secure_zero(hHex, sizeof(hHex));
    return YES;
}

- (BOOL)checkSecret:(NSString *)secret saltHex:(NSString *)saltHex hashHex:(NSString *)hashHex {
    if (!secret.length || saltHex.length != 32 || hashHex.length != 64) return NO;
    uint8_t salt[16], expected[32], got[32];
    if (!baldur_hex_decode(saltHex.UTF8String, salt, sizeof(salt))) return NO;
    if (!baldur_hex_decode(hashHex.UTF8String, expected, sizeof(expected))) return NO;
    NSData *utf8 = [secret dataUsingEncoding:NSUTF8StringEncoding];
    baldur_pbkdf2_sha256((const uint8_t *)utf8.bytes, utf8.length, salt, sizeof(salt),
                         kBaldurPbkdf2Iterations, got);
    BOOL ok = baldur_ct_equal(got, expected, sizeof(got)) ? YES : NO;
    baldur_secure_zero(salt, sizeof(salt));
    baldur_secure_zero(expected, sizeof(expected));
    baldur_secure_zero(got, sizeof(got));
    return ok;
}

- (BOOL)setPin:(NSString *)pin {
    if (!pin || !baldur_pin_valid(pin.UTF8String)) return NO;
    NSString *sh = nil, *hh = nil;
    if (![self hashSecret:pin saltHexOut:&sh hashHexOut:&hh]) return NO;
    _pinSaltHex = sh;
    _pinHashHex = hh;
    _pinLength = (NSInteger)pin.length;
    _pinEnabled = YES;
    _enabled = YES;
    if (!_patternEnabled) _defaultMode = @"pin";
    baldur_lockout_record_success(&_lockout);
    [self save];
    return YES;
}

- (void)clearPin {
    _pinEnabled = NO;
    _pinSaltHex = nil;
    _pinHashHex = nil;
    if (!_patternEnabled) _enabled = NO;
    else _defaultMode = @"pattern";
    [self save];
}

- (BOOL)setPatternString:(NSString *)pattern {
    if (!pattern || pattern.length < 7) return NO; // "0-1-2-3" min 7 chars
    NSString *sh = nil, *hh = nil;
    if (![self hashSecret:pattern saltHexOut:&sh hashHexOut:&hh]) return NO;
    _patternSaltHex = sh;
    _patternHashHex = hh;
    _patternEnabled = YES;
    _enabled = YES;
    if (!_pinEnabled) _defaultMode = @"pattern";
    baldur_lockout_record_success(&_lockout);
    [self save];
    return YES;
}

- (void)clearPattern {
    _patternEnabled = NO;
    _patternSaltHex = nil;
    _patternHashHex = nil;
    if (!_pinEnabled) _enabled = NO;
    else _defaultMode = @"pin";
    [self save];
}

- (BaldurLockoutDecision)currentLockoutDecision {
    return baldur_lockout_evaluate(&_lockout, (int64_t)time(NULL));
}

- (BOOL)verifyPin:(NSString *)pin decisionOut:(BaldurLockoutDecision *)dOut {
    int64_t now = (int64_t)time(NULL);
    BaldurLockoutDecision d = baldur_lockout_evaluate(&_lockout, now);
    if (!d.allowed) {
        if (dOut) *dOut = d;
        return NO;
    }
    BOOL ok = _pinEnabled && [self checkSecret:pin saltHex:_pinSaltHex hashHex:_pinHashHex];
    if (ok) {
        baldur_lockout_record_success(&_lockout);
        [self save];
        if (dOut) *dOut = baldur_lockout_evaluate(&_lockout, now);
        return YES;
    }
    d = baldur_lockout_record_fail(&_lockout, now);
    [self save];
    if (dOut) *dOut = d;
    return NO;
}

- (BOOL)verifyPatternString:(NSString *)pattern decisionOut:(BaldurLockoutDecision *)dOut {
    int64_t now = (int64_t)time(NULL);
    BaldurLockoutDecision d = baldur_lockout_evaluate(&_lockout, now);
    if (!d.allowed) {
        if (dOut) *dOut = d;
        return NO;
    }
    BOOL ok = _patternEnabled && [self checkSecret:pattern saltHex:_patternSaltHex hashHex:_patternHashHex];
    if (ok) {
        baldur_lockout_record_success(&_lockout);
        [self save];
        if (dOut) *dOut = baldur_lockout_evaluate(&_lockout, now);
        return YES;
    }
    d = baldur_lockout_record_fail(&_lockout, now);
    [self save];
    if (dOut) *dOut = d;
    return NO;
}

- (void)verifySystemPassword:(NSString *)password completion:(void (^)(BOOL ok, NSString *errMsg))completion {
    NSString *pwCopy = [password copy] ?: @"";
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        NSString *err = nil;
        BOOL ok = baldurVerifySystemPasswordSync(pwCopy, &err);
        dispatch_async(dispatch_get_main_queue(), ^{
            BaldurUnlockStore *s = weakSelf;
            if (ok && s) {
                baldur_lockout_record_success(&s->_lockout);
                [s save];
            }
            if (completion) completion(ok, err);
        });
    });
}
@end

// -----------------------------------------------------------------------------
// One-Shot Static Blurred Wallpaper Renderer (NO live full-screen NSVisualEffectView)
// -----------------------------------------------------------------------------
static inline NSImage *baldurRenderBlurredWallpaper(NSScreen *screen) {
    NSScreen *scr = screen ?: [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSURL *url = scr ? [[NSWorkspace sharedWorkspace] desktopImageURLForScreen:scr] : nil;
    NSArray<NSString *> *fallbacks = @[
        @"/System/Library/Desktop Pictures/Sequoia Sunrise.heic",
        @"/System/Library/Desktop Pictures/Sonoma Horizon.heic",
        @"/System/Library/Desktop Pictures/Ventura Graphic.heic",
        @"/System/Library/Desktop Pictures/Monterey Graphic.heic",
        @"/System/Library/Desktop Pictures/Solid Colors/Midnight.png",
    ];

    CIImage *src = nil;
    if (url && [[NSFileManager defaultManager] fileExistsAtPath:url.path]) {
        BOOL isDir = NO;
        [[NSFileManager defaultManager] fileExistsAtPath:url.path isDirectory:&isDir];
        if (!isDir) src = [CIImage imageWithContentsOfURL:url];
    }
    if (!src) {
        for (NSString *p in fallbacks) {
            if ([[NSFileManager defaultManager] fileExistsAtPath:p]) {
                src = [CIImage imageWithContentsOfURL:[NSURL fileURLWithPath:p]];
                if (src) break;
            }
        }
    }
    if (!src) return nil;

    CGRect ext = src.extent;
    if (ext.size.width < 16.0 || ext.size.height < 16.0) return nil;

    // Downsample to <= 960px long edge so Gaussian blur runs in < 25ms and uses minimal RAM
    CGFloat maxDim = MAX(ext.size.width, ext.size.height);
    CGFloat scale = (maxDim > 960.0) ? (960.0 / maxDim) : 1.0;
    CIImage *scaled = (scale < 0.99)
        ? [src imageByApplyingTransform:CGAffineTransformMakeScale(scale, scale)]
        : src;
    CGRect scaledExt = scaled.extent;

    CIImage *clamped = [scaled imageByClampingToExtent];
    CIFilter *blur = [CIFilter filterWithName:@"CIGaussianBlur"];
    [blur setValue:clamped forKey:kCIInputImageKey];
    [blur setValue:@(22.0) forKey:kCIInputRadiusKey];
    CIImage *outImg = [blur.outputImage imageByCroppingToRect:scaledExt];
    if (!outImg) return nil;

    CIContext *ctx = [CIContext contextWithOptions:@{ kCIContextUseSoftwareRenderer: @NO }];
    CGImageRef cg = [ctx createCGImage:outImg fromRect:scaledExt];
    if (!cg) return nil;
    NSImage *res = [[NSImage alloc] initWithCGImage:cg size:NSMakeSize(scaledExt.size.width, scaledExt.size.height)];
    CGImageRelease(cg);
    return res;
}

// -----------------------------------------------------------------------------
// Reusable 9-Dot Pattern Gesture Grid View (used by both Lock Screen & Setup Sheet)
// -----------------------------------------------------------------------------
@class BaldurPatternGridView;

@interface BaldurPatternTouchGR : NSGestureRecognizer
@property (nonatomic, weak) BaldurPatternGridView *gridView;
- (instancetype)initWithGridView:(BaldurPatternGridView *)gv;
@end

@interface BaldurPatternGridView : NSView
@property (nonatomic, assign) BOOL hideTrail;
@property (nonatomic, assign) BOOL disabled;
@property (nonatomic, assign) BOOL errorHighlight;
@property (nonatomic, copy) void (^onPatternCompleted)(NSString *pattern, int nodeCount);
@property (nonatomic, copy) void (^onInteractionStarted)(void);
- (void)resetVisuals;
- (void)flashError;
- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveTouch;
@end

@implementation BaldurPatternTouchGR
- (instancetype)initWithGridView:(BaldurPatternGridView *)gv {
    self = [super initWithTarget:nil action:nil];
    if (self) {
        _gridView = gv;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.delaysPrimaryMouseButtonEvents = NO;
    }
    return self;
}
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [self.gridView handleTouch:event phase:NSTouchPhaseBegan];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
    else if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesMovedWithEvent:(NSEvent *)event {
    [self.gridView handleTouch:event phase:NSTouchPhaseMoved];
    if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesEndedWithEvent:(NSEvent *)event {
    [self.gridView handleTouch:event phase:NSTouchPhaseEnded];
    if (![self.gridView hasActiveTouch]) self.state = NSGestureRecognizerStateEnded;
}
- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self.gridView handleTouch:event phase:NSTouchPhaseCancelled];
    if (![self.gridView hasActiveTouch]) self.state = NSGestureRecognizerStateCancelled;
}
@end

@implementation BaldurPatternGridView {
    int _nodes[9];
    int _nodeCount;
    BOOL _tracking;
    NSPoint _fingerPt;
    id _activeTouchId;
    NSTimeInterval _lastDirectTouchTime;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        [self addGestureRecognizer:[[BaldurPatternTouchGR alloc] initWithGridView:self]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (BOOL)hasActiveTouch { return _activeTouchId != nil; }

- (NSPoint)centerForNode:(int)idx {
    NSRect b = self.bounds;
    CGFloat pad = MIN(b.size.width, b.size.height) * 0.19;
    CGFloat usableW = b.size.width - 2.0 * pad;
    CGFloat usableH = b.size.height - 2.0 * pad;
    int r = idx / 3, c = idx % 3;
    return NSMakePoint(pad + usableW * ((CGFloat)c / 2.0),
                       pad + usableH * ((CGFloat)r / 2.0));
}

- (CGFloat)hitRadius {
    return MAX(22.0, MIN(self.bounds.size.width, self.bounds.size.height) * 0.125);
}

- (int)hitTestNodeAt:(NSPoint)p {
    CGFloat hr = [self hitRadius];
    for (int i = 0; i < 9; ++i) {
        NSPoint c = [self centerForNode:i];
        if (hypot(p.x - c.x, p.y - c.y) <= hr) return i;
    }
    return -1;
}

- (void)resetVisuals {
    _nodeCount = 0;
    _tracking = NO;
    _errorHighlight = NO;
    [self setNeedsDisplay:YES];
}

- (void)flashError {
    _errorHighlight = YES;
    [self setNeedsDisplay:YES];
    CAKeyframeAnimation *shake = [CAKeyframeAnimation animationWithKeyPath:@"transform.translation.x"];
    shake.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionLinear];
    shake.duration = 0.36;
    shake.values = @[ @0, @(-12), @(12), @(-9), @(9), @(-4), @(4), @0 ];
    [self.layer addAnimation:shake forKey:@"baldurPatternShake"];
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(420 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        [weakSelf resetVisuals];
    });
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, 26.0, 0.32, 0.24);

    NSColor *accent = _errorHighlight
        ? [NSColor colorWithSRGBRed:1.0 green:0.32 blue:0.32 alpha:0.95]
        : [NSColor colorWithSRGBRed:0.30 green:0.68 blue:1.00 alpha:0.95];

    // Draw trail lines unless hideTrail is enabled
    if (!_hideTrail && _nodeCount > 0) {
        NSBezierPath *line = [NSBezierPath bezierPath];
        line.lineWidth = 4.0;
        line.lineCapStyle = NSLineCapStyleRound;
        line.lineJoinStyle = NSLineJoinStyleRound;
        [line moveToPoint:[self centerForNode:_nodes[0]]];
        for (int i = 1; i < _nodeCount; ++i) {
            [line lineToPoint:[self centerForNode:_nodes[i]]];
        }
        if (_tracking) [line lineToPoint:_fingerPt];
        [[accent colorWithAlphaComponent:0.72] setStroke];
        [line stroke];
    }

    // Draw 3x3 Liquid Glass nodes
    CGFloat outerR = MAX(14.0, MIN(b.size.width, b.size.height) * 0.088);
    CGFloat innerR = MAX(5.0, outerR * 0.34);
    for (int i = 0; i < 9; ++i) {
        NSPoint c = [self centerForNode:i];
        BOOL visited = !_hideTrail && baldur_pattern_contains(_nodes, _nodeCount, i);

        NSRect outerRect = NSMakeRect(c.x - outerR, c.y - outerR, outerR * 2.0, outerR * 2.0);
        NSBezierPath *op = [NSBezierPath bezierPathWithOvalInRect:outerRect];
        if (visited) {
            [[accent colorWithAlphaComponent:0.28] setFill];
            [op fill];
            [accent setStroke];
            op.lineWidth = 1.8;
            [op stroke];
        } else {
            [[NSColor colorWithWhite:1.0 alpha:0.12] setFill];
            [op fill];
            [[NSColor colorWithWhite:1.0 alpha:0.28] setStroke];
            op.lineWidth = 1.0;
            [op stroke];
        }

        NSRect innerRect = NSMakeRect(c.x - innerR, c.y - innerR, innerR * 2.0, innerR * 2.0);
        NSBezierPath *ip = [NSBezierPath bezierPathWithOvalInRect:innerRect];
        [(visited ? [NSColor whiteColor] : [NSColor colorWithWhite:1.0 alpha:0.78]) setFill];
        [ip fill];
    }
}

- (void)beginAt:(NSPoint)p {
    if (_disabled) return;
    if (self.onInteractionStarted) self.onInteractionStarted();
    _errorHighlight = NO;
    _nodeCount = 0;
    _tracking = YES;
    _fingerPt = p;
    int hit = [self hitTestNodeAt:p];
    if (hit >= 0) {
        baldur_pattern_append_node(_nodes, &_nodeCount, 9, hit);
    }
    [self setNeedsDisplay:YES];
}

- (void)moveAt:(NSPoint)p {
    if (!_tracking || _disabled) return;
    _fingerPt = p;
    int hit = [self hitTestNodeAt:p];
    if (hit >= 0) {
        baldur_pattern_append_node(_nodes, &_nodeCount, 9, hit);
    }
    [self setNeedsDisplay:YES];
}

- (void)endTracking {
    if (!_tracking) return;
    _tracking = NO;
    int cnt = _nodeCount;
    char buf[24] = {0};
    NSString *pat = nil;
    if (cnt >= 4 && baldur_pattern_format(_nodes, cnt, buf, sizeof(buf))) {
        pat = [NSString stringWithUTF8String:buf];
    }
    [self setNeedsDisplay:YES];
    if (self.onPatternCompleted) {
        self.onPatternCompleted(pat, cnt);
    }
}

- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase {
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSTouch *t = [[event touchesMatchingPhase:phase inView:self] anyObject];
    if (!t) return;
    NSPoint p = [t locationInView:self];
    if (phase == NSTouchPhaseBegan) {
        _activeTouchId = t.identity;
        [self beginAt:p];
    } else if (phase == NSTouchPhaseMoved) {
        if (!_activeTouchId) { _activeTouchId = t.identity; [self beginAt:p]; }
        else if ([t.identity isEqual:_activeTouchId]) [self moveAt:p];
    } else if (phase == NSTouchPhaseEnded || phase == NSTouchPhaseCancelled) {
        if (!_activeTouchId || [t.identity isEqual:_activeTouchId]) {
            _activeTouchId = nil;
            if (phase == NSTouchPhaseEnded) [self endTracking];
            else [self resetVisuals];
        }
    }
}

- (void)mouseDown:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self beginAt:[self convertPoint:event.locationInWindow fromView:nil]];
}
- (void)mouseDragged:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self moveAt:[self convertPoint:event.locationInWindow fromView:nil]];
}
- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self endTracking];
}
@end

// -----------------------------------------------------------------------------
// Reusable Liquid Glass 4-Digit PIN Pad View (Zero-Latency Touch Down + Shake)
// -----------------------------------------------------------------------------
@class BaldurPinPadView;

@interface BaldurPinTouchGR : NSGestureRecognizer
@property (nonatomic, weak) BaldurPinPadView *pinView;
- (instancetype)initWithPinView:(BaldurPinPadView *)pv;
@end

@interface BaldurPinPadView : NSView
@property (nonatomic, assign) NSInteger targetLength;
@property (nonatomic, assign) NSInteger enteredLength;
@property (nonatomic, assign) BOOL showPatternSwitch;
@property (nonatomic, assign) BOOL disabled;
@property (nonatomic, assign) BOOL errorHighlight;
@property (nonatomic, copy) NSString *promptText;
@property (nonatomic, copy) void (^onDigitPressed)(NSString *digit);
@property (nonatomic, copy) void (^onBackspacePressed)(void);
@property (nonatomic, copy) void (^onSwitchToPattern)(void);
- (void)flashError;
- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveTouch;
@end

@implementation BaldurPinTouchGR
- (instancetype)initWithPinView:(BaldurPinPadView *)pv {
    self = [super initWithTarget:nil action:nil];
    if (self) {
        _pinView = pv;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.delaysPrimaryMouseButtonEvents = NO;
    }
    return self;
}
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [self.pinView handleTouch:event phase:NSTouchPhaseBegan];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
}
- (void)touchesEndedWithEvent:(NSEvent *)event {
    [self.pinView handleTouch:event phase:NSTouchPhaseEnded];
    if (![self.pinView hasActiveTouch]) self.state = NSGestureRecognizerStateEnded;
}
- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self.pinView handleTouch:event phase:NSTouchPhaseCancelled];
    if (![self.pinView hasActiveTouch]) self.state = NSGestureRecognizerStateCancelled;
}
@end

@implementation BaldurPinPadView {
    NSRect _btnRects[12];
    int _pressedIdx;
    id _activeTouchId;
    NSTimeInterval _lastDirectTouchTime;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _targetLength = 4;
        _pressedIdx = -1;
        self.wantsLayer = YES;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        [self addGestureRecognizer:[[BaldurPinTouchGR alloc] initWithPinView:self]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (BOOL)hasActiveTouch { return _activeTouchId != nil; }

- (void)layoutKeys {
    NSRect b = self.bounds;
    CGFloat topY = (b.size.height < 310.0) ? 46.0 : 58.0;
    CGFloat availH = MAX(160.0, b.size.height - topY - 6.0);
    CGFloat gapX = (b.size.height < 310.0) ? 12.0 : 16.0;
    CGFloat gapY = (b.size.height < 310.0) ? 7.0 : 12.0;
    CGFloat dByW = (b.size.width - 2.0 * gapX - 16.0) / 3.0;
    CGFloat dByH = (availH - 3.0 * gapY) / 4.0;
    CGFloat diam = floor(MAX(36.0, MIN(68.0, MIN(dByW, dByH))));
    CGFloat gridW = diam * 3.0 + gapX * 2.0;
    CGFloat startX = floor((b.size.width - gridW) * 0.5);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 3; ++c) {
            _btnRects[r * 3 + c] = NSMakeRect(startX + c * (diam + gapX),
                                              topY + r * (diam + gapY),
                                              diam, diam);
        }
    }
}

- (void)flashError {
    _errorHighlight = YES;
    [self setNeedsDisplay:YES];
    CAKeyframeAnimation *shake = [CAKeyframeAnimation animationWithKeyPath:@"transform.translation.x"];
    shake.timingFunction = [CAMediaTimingFunction functionWithName:kCAMediaTimingFunctionLinear];
    shake.duration = 0.36;
    shake.values = @[ @0, @(-12), @(12), @(-9), @(9), @(-4), @(4), @0 ];
    [self.layer addAnimation:shake forKey:@"baldurPinShake"];
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(420 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurPinPadView *s = weakSelf;
        if (!s) return;
        s->_errorHighlight = NO;
        [s setNeedsDisplay:YES];
    });
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self layoutKeys];
    NSRect b = self.bounds;

    // Prompt text
    NSString *prompt = _promptText ?: @"Enter 4-Digit PIN";
    NSDictionary *pa = @{
        NSFontAttributeName: [NSFont systemFontOfSize:13.0 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: _errorHighlight
            ? [NSColor colorWithSRGBRed:1.0 green:0.42 blue:0.42 alpha:0.96]
            : [NSColor colorWithWhite:1.0 alpha:0.86],
    };
    NSSize psz = [prompt sizeWithAttributes:pa];
    [prompt drawAtPoint:NSMakePoint(round((b.size.width - psz.width) * 0.5), 4.0) withAttributes:pa];

    // PIN dots
    NSInteger nDots = MAX(4, MIN(8, _targetLength));
    CGFloat dotD = 12.0, dotGap = 14.0;
    CGFloat dotsW = nDots * dotD + (nDots - 1) * dotGap;
    CGFloat dx0 = round((b.size.width - dotsW) * 0.5);
    for (NSInteger i = 0; i < nDots; ++i) {
        NSRect dr = NSMakeRect(dx0 + i * (dotD + dotGap), 29.0, dotD, dotD);
        NSBezierPath *dp = [NSBezierPath bezierPathWithOvalInRect:dr];
        if (i < _enteredLength) {
            NSColor *fc = _errorHighlight
                ? [NSColor colorWithSRGBRed:1.0 green:0.35 blue:0.35 alpha:0.96]
                : [NSColor whiteColor];
            [fc setFill];
            [dp fill];
        } else {
            [[NSColor colorWithWhite:1.0 alpha:0.14] setFill];
            [dp fill];
            [[NSColor colorWithWhite:1.0 alpha:0.55] setStroke];
            dp.lineWidth = 1.25;
            [dp stroke];
        }
    }

    static const char *kDigits[12] = { "1","2","3","4","5","6","7","8","9", NULL,"0", NULL };
    static const char *kSubs[12]   = { "","ABC","DEF","GHI","JKL","MNO","PQRS","TUV","WXYZ", NULL,"", NULL };

    for (int i = 0; i < 12; ++i) {
        if (i == 9 && !_showPatternSwitch) continue;
        NSRect r = _btnRects[i];
        BOOL pressed = (i == _pressedIdx);
        BOOL isDigit = (kDigits[i] != NULL);

        NSBezierPath *circle = [NSBezierPath bezierPathWithOvalInRect:r];
        if (isDigit) {
            CGFloat alpha = _disabled ? 0.08 : (pressed ? 0.42 : 0.16);
            [[NSColor colorWithWhite:1.0 alpha:alpha] setFill];
            [circle fill];
            [[NSColor colorWithWhite:1.0 alpha:(pressed ? 0.55 : 0.28)] setStroke];
            circle.lineWidth = 1.0;
            [circle stroke];

            NSString *numStr = [NSString stringWithUTF8String:kDigits[i]];
            CGFloat numPt = round(r.size.height * 0.40);
            NSDictionary *na = @{
                NSFontAttributeName: [NSFont systemFontOfSize:numPt weight:NSFontWeightRegular],
                NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:(_disabled ? 0.40 : 0.98)],
            };
            NSSize nsz = [numStr sizeWithAttributes:na];
            const char *sub = kSubs[i];
            if (sub && sub[0]) {
                [numStr drawAtPoint:NSMakePoint(round(NSMidX(r) - nsz.width * 0.5),
                                                round(r.origin.y + r.size.height * 0.15))
                     withAttributes:na];
                NSString *subStr = [NSString stringWithUTF8String:sub];
                NSDictionary *sa = @{
                    NSFontAttributeName: [NSFont systemFontOfSize:MAX(8.0, round(r.size.height * 0.145)) weight:NSFontWeightMedium],
                    NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:(_disabled ? 0.28 : 0.62)],
                };
                NSSize ssz = [subStr sizeWithAttributes:sa];
                [subStr drawAtPoint:NSMakePoint(round(NSMidX(r) - ssz.width * 0.5),
                                                round(r.origin.y + r.size.height * 0.65))
                     withAttributes:sa];
            } else {
                [numStr drawAtPoint:NSMakePoint(round(NSMidX(r) - nsz.width * 0.5),
                                                round(NSMidY(r) - nsz.height * 0.5))
                     withAttributes:na];
            }
        } else {
            // Bottom-left pattern toggle or bottom-right backspace
            CGFloat alpha = pressed ? 0.34 : 0.10;
            [[NSColor colorWithWhite:1.0 alpha:alpha] setFill];
            [circle fill];
            [[NSColor colorWithWhite:1.0 alpha:0.20] setStroke];
            circle.lineWidth = 0.85;
            [circle stroke];
            NSString *sym = (i == 9) ? @"circle.grid.3x3.fill" : @"delete.left";
            NSImage *img = baldurSymbolImage(sym, round(r.size.height * 0.30), NSFontWeightMedium,
                                             [NSColor colorWithWhite:1.0 alpha:0.92]);
            if (img) {
                [img drawInRect:NSMakeRect(round(NSMidX(r) - img.size.width * 0.5),
                                           round(NSMidY(r) - img.size.height * 0.5),
                                           img.size.width, img.size.height)
                       fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
            }
        }
    }
}

- (int)hitTestKey:(NSPoint)p {
    [self layoutKeys];
    for (int i = 0; i < 12; ++i) {
        if (i == 9 && !_showPatternSwitch) continue;
        NSRect r = _btnRects[i];
        CGFloat rad = r.size.width * 0.5 + 4.0;
        if (hypot(p.x - NSMidX(r), p.y - NSMidY(r)) <= rad) return i;
    }
    return -1;
}

- (void)fireKeyIdx:(int)idx {
    if (_disabled || idx < 0 || idx >= 12) return;
    static const char *kDigits[12] = { "1","2","3","4","5","6","7","8","9", NULL,"0", NULL };
    if (kDigits[idx]) {
        if (self.onDigitPressed) self.onDigitPressed([NSString stringWithUTF8String:kDigits[idx]]);
    } else if (idx == 9) {
        if (self.onSwitchToPattern) self.onSwitchToPattern();
    } else if (idx == 11) {
        if (self.onBackspacePressed) self.onBackspacePressed();
    }
}

- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase {
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSTouch *t = [[event touchesMatchingPhase:phase inView:self] anyObject];
    if (!t) return;
    NSPoint p = [t locationInView:self];
    if (phase == NSTouchPhaseBegan) {
        _activeTouchId = t.identity;
        int idx = [self hitTestKey:p];
        _pressedIdx = idx;
        [self setNeedsDisplay:YES];
        if (idx >= 0) [self fireKeyIdx:idx];
    } else if (phase == NSTouchPhaseEnded || phase == NSTouchPhaseCancelled) {
        if (!_activeTouchId || [t.identity isEqual:_activeTouchId]) {
            if (phase == NSTouchPhaseEnded && _pressedIdx < 0) {
                int idx = [self hitTestKey:p];
                if (idx >= 0) [self fireKeyIdx:idx];
            }
            _activeTouchId = nil;
            _pressedIdx = -1;
            [self setNeedsDisplay:YES];
        }
    }
}

- (void)mouseDown:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    int idx = [self hitTestKey:p];
    _pressedIdx = idx;
    [self setNeedsDisplay:YES];
    if (idx >= 0) [self fireKeyIdx:idx];
}

- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    _pressedIdx = -1;
    [self setNeedsDisplay:YES];
}
@end

// -----------------------------------------------------------------------------
// Compact Built-In Liquid Glass Password + Touch Keyboard View (for System Password)
// -----------------------------------------------------------------------------
@class BaldurLockSysPassView;

@interface BaldurSysPassTouchGR : NSGestureRecognizer
@property (nonatomic, weak) BaldurLockSysPassView *hostView;
- (instancetype)initWithHost:(BaldurLockSysPassView *)hv;
@end

@interface BaldurLockSysPassView : NSView
@property (nonatomic, strong) NSMutableString *buffer;
@property (nonatomic, copy) NSString *statusText;
@property (nonatomic, assign) BOOL verifying;
@property (nonatomic, assign) BOOL errorHighlight;
@property (nonatomic, copy) void (^onSubmit)(NSString *password);
- (void)clearBuffer;
- (void)appendCharacter:(NSString *)ch;
- (void)backspace;
- (void)submitCurrent;
- (void)flashError:(NSString *)msg;
- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveTouch;
@end

@implementation BaldurSysPassTouchGR
- (instancetype)initWithHost:(BaldurLockSysPassView *)hv {
    self = [super initWithTarget:nil action:nil];
    if (self) {
        _hostView = hv;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.delaysPrimaryMouseButtonEvents = NO;
    }
    return self;
}
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [self.hostView handleTouch:event phase:NSTouchPhaseBegan];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
}
- (void)touchesEndedWithEvent:(NSEvent *)event {
    [self.hostView handleTouch:event phase:NSTouchPhaseEnded];
    if (![self.hostView hasActiveTouch]) self.state = NSGestureRecognizerStateEnded;
}
- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self.hostView handleTouch:event phase:NSTouchPhaseCancelled];
    if (![self.hostView hasActiveTouch]) self.state = NSGestureRecognizerStateCancelled;
}
@end

typedef struct {
    NSRect rect;
    const char *label;
    int kind; // 0=char, 1=shift, 2=bksp, 3=layer, 4=space, 5=return, 6=reveal
} BaldurMiniKey;

@implementation BaldurLockSysPassView {
    int _shiftState; // 0=off, 1=one-shot, 2=caps
    NSTimeInterval _lastShiftTap;
    int _layer; // 0=abc, 1=123, 2=sym
    BOOL _revealText;
    BaldurMiniKey _keys[48];
    int _keyCount;
    NSRect _fieldRect;
    NSRect _submitBtnRect;
    NSRect _eyeBtnRect;
    int _pressedIdx;
    id _activeTouchId;
    NSTimeInterval _lastDirectTouchTime;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _buffer = [NSMutableString string];
        _pressedIdx = -1;
        self.wantsLayer = YES;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        [self addGestureRecognizer:[[BaldurSysPassTouchGR alloc] initWithHost:self]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (BOOL)hasActiveTouch { return _activeTouchId != nil; }

- (void)clearBuffer {
    [_buffer setString:@""];
    _errorHighlight = NO;
    [self setNeedsDisplay:YES];
}

- (void)appendCharacter:(NSString *)ch {
    if (_verifying || !ch.length) return;
    if (_buffer.length < 128) [_buffer appendString:ch];
    _errorHighlight = NO;
    [self setNeedsDisplay:YES];
}

- (void)backspace {
    if (_verifying || _buffer.length == 0) return;
    [_buffer deleteCharactersInRange:NSMakeRange(_buffer.length - 1, 1)];
    [self setNeedsDisplay:YES];
}

- (void)submitCurrent {
    if (_verifying) return;
    if (self.onSubmit) self.onSubmit([_buffer copy]);
}

- (void)flashError:(NSString *)msg {
    _statusText = msg;
    _errorHighlight = YES;
    [_buffer setString:@""];
    [self setNeedsDisplay:YES];
    CAKeyframeAnimation *shake = [CAKeyframeAnimation animationWithKeyPath:@"transform.translation.x"];
    shake.duration = 0.35;
    shake.values = @[ @0, @(-10), @(10), @(-7), @(7), @(-3), @(3), @0 ];
    [self.layer addAnimation:shake forKey:@"baldurSysPwShake"];
}

- (void)buildMiniLayout {
    _keyCount = 0;
    NSRect b = self.bounds;
    CGFloat pad = 12.0;
    _fieldRect = NSMakeRect(pad, 30.0, b.size.width - pad * 2.0 - 76.0, 40.0);
    _eyeBtnRect = NSMakeRect(NSMaxX(_fieldRect) - 34.0, _fieldRect.origin.y + 4.0, 30.0, 32.0);
    _submitBtnRect = NSMakeRect(NSMaxX(_fieldRect) + 8.0, 30.0, 68.0, 40.0);

    static const char *kR0Abc[10] = { "q","w","e","r","t","y","u","i","o","p" };
    static const char *kR1Abc[9]  = { "a","s","d","f","g","h","j","k","l" };
    static const char *kR2Abc[9]  = { "⇧","z","x","c","v","b","n","m","⌫" };
    static const char *kR0Num[10] = { "1","2","3","4","5","6","7","8","9","0" };
    static const char *kR1Num[9]  = { "-","/",":",";","(",")","$","&","@" };
    static const char *kR2Num[9]  = { "#+=",".",",","?","!","'","\"","_","⌫" };
    static const char *kR0Sym[10] = { "[","]","{","}","#","%","^","*","+","=" };
    static const char *kR1Sym[9]  = { "_","\\","|","~","<",">","`","/","?" };
    static const char *kR2Sym[9]  = { "123",".",",",";",":","(",")","!","⌫" };

    const char **r0 = (_layer == 0) ? kR0Abc : (_layer == 1 ? kR0Num : kR0Sym);
    const char **r1 = (_layer == 0) ? kR1Abc : (_layer == 1 ? kR1Num : kR1Sym);
    const char **r2 = (_layer == 0) ? kR2Abc : (_layer == 1 ? kR2Num : kR2Sym);

    CGFloat kbTop = 82.0;
    CGFloat kbH = MAX(150.0, b.size.height - kbTop - 10.0);
    CGFloat gap = 5.0;
    CGFloat rowH = floor((kbH - gap * 3.0) / 4.0);
    CGFloat innerW = b.size.width - pad * 2.0;

    // Row 0 (10 keys)
    CGFloat kw0 = (innerW - gap * 9.0) / 10.0;
    for (int i = 0; i < 10; ++i) {
        _keys[_keyCount++] = (BaldurMiniKey){ NSMakeRect(pad + i * (kw0 + gap), kbTop, kw0, rowH), r0[i], 0 };
    }
    // Row 1 (9 keys, slightly inset)
    CGFloat ins1 = kw0 * 0.45;
    CGFloat kw1 = (innerW - ins1 * 2.0 - gap * 8.0) / 9.0;
    for (int i = 0; i < 9; ++i) {
        _keys[_keyCount++] = (BaldurMiniKey){ NSMakeRect(pad + ins1 + i * (kw1 + gap), kbTop + rowH + gap, kw1, rowH), r1[i], 0 };
    }
    // Row 2 (9 keys: shift/layer + 7 + bksp)
    CGFloat wFunc = kw0 * 1.38;
    CGFloat kw2 = (innerW - wFunc * 2.0 - gap * 8.0) / 7.0;
    CGFloat x = pad;
    CGFloat y2 = kbTop + (rowH + gap) * 2.0;
    for (int i = 0; i < 9; ++i) {
        CGFloat w = (i == 0 || i == 8) ? wFunc : kw2;
        int kind = 0;
        if (i == 0) kind = (_layer == 0) ? 1 : 3;
        else if (i == 8) kind = 2;
        _keys[_keyCount++] = (BaldurMiniKey){ NSMakeRect(x, y2, w, rowH), r2[i], kind };
        x += w + gap;
    }
    // Row 3 (layer, space, return)
    CGFloat y3 = kbTop + (rowH + gap) * 3.0;
    CGFloat wL = innerW * 0.22;
    CGFloat wRet = innerW * 0.24;
    CGFloat wSp = innerW - wL - wRet - gap * 2.0;
    _keys[_keyCount++] = (BaldurMiniKey){ NSMakeRect(pad, y3, wL, rowH), (_layer == 0) ? "123" : "ABC", 3 };
    _keys[_keyCount++] = (BaldurMiniKey){ NSMakeRect(pad + wL + gap, y3, wSp, rowH), "Space", 4 };
    _keys[_keyCount++] = (BaldurMiniKey){ NSMakeRect(pad + wL + wSp + gap * 2.0, y3, wRet, rowH), "Unlock", 5 };
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self buildMiniLayout];
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, 22.0, 0.42, 0.24);

    // Header status line
    NSString *st = _statusText.length ? _statusText
        : [NSString stringWithFormat:@"Enter macOS login password for %@", NSUserName()];
    NSDictionary *sa = @{
        NSFontAttributeName: [NSFont systemFontOfSize:12.0 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: _errorHighlight
            ? [NSColor colorWithSRGBRed:1.0 green:0.42 blue:0.42 alpha:0.96]
            : [NSColor colorWithWhite:1.0 alpha:0.84],
    };
    NSSize ssz = [st sizeWithAttributes:sa];
    [st drawAtPoint:NSMakePoint(round((b.size.width - ssz.width) * 0.5), 8.0) withAttributes:sa];

    // Password capsule
    NSBezierPath *fp = [NSBezierPath bezierPathWithRoundedRect:_fieldRect xRadius:12.0 yRadius:12.0];
    [[NSColor colorWithWhite:0.0 alpha:0.32] setFill];
    [fp fill];
    [[NSColor colorWithWhite:1.0 alpha:(_errorHighlight ? 0.55 : 0.26)] setStroke];
    fp.lineWidth = 1.0;
    [fp stroke];

    NSString *shown = nil;
    if (_buffer.length == 0) {
        shown = @"Tap keyboard below or use external keyboard";
    } else if (_revealText) {
        shown = _buffer;
    } else {
        NSMutableString *dots = [NSMutableString stringWithCapacity:_buffer.length];
        for (NSUInteger i = 0; i < _buffer.length; ++i) [dots appendString:@"•"];
        shown = dots;
    }
    NSDictionary *fa = @{
        NSFontAttributeName: [NSFont systemFontOfSize:(_buffer.length ? 15.0 : 12.0)
                                               weight:(_buffer.length ? NSFontWeightSemibold : NSFontWeightRegular)],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:(_buffer.length ? 0.96 : 0.46)],
    };
    NSRect textClip = NSMakeRect(_fieldRect.origin.x + 12.0, _fieldRect.origin.y + 9.0,
                                 _fieldRect.size.width - 46.0, 24.0);
    [shown drawInRect:textClip withAttributes:fa];

    // Reveal eye icon
    NSImage *eye = baldurSymbolImage(_revealText ? @"eye.slash.fill" : @"eye.fill", 13.0, NSFontWeightMedium,
                                     [NSColor colorWithWhite:1.0 alpha:0.70]);
    if (eye) {
        [eye drawInRect:NSMakeRect(round(NSMidX(_eyeBtnRect) - eye.size.width * 0.5),
                                   round(NSMidY(_eyeBtnRect) - eye.size.height * 0.5),
                                   eye.size.width, eye.size.height)
               fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Submit blue capsule
    NSBezierPath *sb = [NSBezierPath bezierPathWithRoundedRect:_submitBtnRect xRadius:12.0 yRadius:12.0];
    [[baldurAccentBlue() colorWithAlphaComponent:(_verifying ? 0.50 : 0.94)] setFill];
    [sb fill];
    NSString *subLbl = _verifying ? @"..." : @"Unlock";
    NSDictionary *sba = @{
        NSFontAttributeName: [NSFont systemFontOfSize:13.0 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: [NSColor whiteColor],
    };
    NSSize sbsz = [subLbl sizeWithAttributes:sba];
    [subLbl drawAtPoint:NSMakePoint(round(NSMidX(_submitBtnRect) - sbsz.width * 0.5),
                                    round(NSMidY(_submitBtnRect) - sbsz.height * 0.5))
         withAttributes:sba];

    // Mini Liquid Glass keyboard keys
    for (int i = 0; i < _keyCount; ++i) {
        BaldurMiniKey k = _keys[i];
        BOOL pressed = (i == _pressedIdx);
        NSBezierPath *kp = [NSBezierPath bezierPathWithRoundedRect:k.rect xRadius:7.5 yRadius:7.5];
        NSColor *bg = nil;
        if (k.kind == 5) {
            bg = [baldurAccentBlue() colorWithAlphaComponent:(pressed ? 1.0 : 0.88)];
        } else if (k.kind == 1 && _shiftState > 0) {
            bg = [baldurAccentBlue() colorWithAlphaComponent:0.82];
        } else if (k.kind == 1 || k.kind == 2 || k.kind == 3) {
            bg = [NSColor colorWithWhite:1.0 alpha:(pressed ? 0.34 : 0.12)];
        } else {
            bg = [NSColor colorWithWhite:1.0 alpha:(pressed ? 0.38 : 0.20)];
        }
        [bg setFill];
        [kp fill];
        [[NSColor colorWithWhite:1.0 alpha:0.16] setStroke];
        kp.lineWidth = 0.6;
        [kp stroke];

        if (k.kind == 1 || k.kind == 2) {
            NSString *sym = (k.kind == 2)
                ? @"delete.left"
                : (_shiftState == 2 ? @"capslock.fill" : (_shiftState == 1 ? @"shift.fill" : @"shift"));
            NSImage *img = baldurSymbolImage(sym, 14.0, NSFontWeightMedium, [NSColor whiteColor]);
            if (img) {
                [img drawInRect:NSMakeRect(round(NSMidX(k.rect) - img.size.width * 0.5),
                                           round(NSMidY(k.rect) - img.size.height * 0.5),
                                           img.size.width, img.size.height)
                       fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
                continue;
            }
        }

        NSString *lbl = [NSString stringWithUTF8String:k.label];
        if (k.kind == 0 && _layer == 0 && _shiftState > 0 && lbl.length == 1) lbl = [lbl uppercaseString];
        CGFloat pt = (lbl.length > 1) ? 11.5 : 15.0;
        NSDictionary *ka = @{
            NSFontAttributeName: [NSFont systemFontOfSize:pt weight:(k.kind == 5 ? NSFontWeightSemibold : NSFontWeightMedium)],
            NSForegroundColorAttributeName: [NSColor whiteColor],
        };
        NSSize ksz = [lbl sizeWithAttributes:ka];
        [lbl drawAtPoint:NSMakePoint(round(NSMidX(k.rect) - ksz.width * 0.5),
                                     round(NSMidY(k.rect) - ksz.height * 0.5))
          withAttributes:ka];
    }
}

- (void)triggerPoint:(NSPoint)p {
    [self buildMiniLayout];
    if (NSPointInRect(p, _eyeBtnRect)) {
        _revealText = !_revealText;
        [self setNeedsDisplay:YES];
        return;
    }
    if (NSPointInRect(p, _submitBtnRect)) {
        [self submitCurrent];
        return;
    }
    for (int i = 0; i < _keyCount; ++i) {
        if (NSPointInRect(p, _keys[i].rect)) {
            _pressedIdx = i;
            [self setNeedsDisplay:YES];
            BaldurMiniKey k = _keys[i];
            if (k.kind == 0) {
                NSString *s = [NSString stringWithUTF8String:k.label];
                if (_layer == 0 && _shiftState > 0) {
                    s = [s uppercaseString];
                    if (_shiftState == 1) _shiftState = 0;
                }
                [self appendCharacter:s];
            } else if (k.kind == 1) {
                NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
                if (_shiftState == 1 && (now - _lastShiftTap) < 0.35) _shiftState = 2;
                else if (_shiftState == 0) _shiftState = 1;
                else _shiftState = 0;
                _lastShiftTap = now;
                [self setNeedsDisplay:YES];
            } else if (k.kind == 2) {
                [self backspace];
            } else if (k.kind == 3) {
                if (_layer == 0) _layer = 1;
                else if (strcmp(k.label, "#+=") == 0) _layer = 2;
                else if (strcmp(k.label, "123") == 0) _layer = 1;
                else _layer = 0;
                [self setNeedsDisplay:YES];
            } else if (k.kind == 4) {
                [self appendCharacter:@" "];
            } else if (k.kind == 5) {
                [self submitCurrent];
            }
            return;
        }
    }
}

- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase {
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSTouch *t = [[event touchesMatchingPhase:phase inView:self] anyObject];
    if (!t) return;
    NSPoint p = [t locationInView:self];
    if (phase == NSTouchPhaseBegan) {
        _activeTouchId = t.identity;
        [self triggerPoint:p];
    } else if (phase == NSTouchPhaseEnded || phase == NSTouchPhaseCancelled) {
        if (!_activeTouchId || [t.identity isEqual:_activeTouchId]) {
            if (phase == NSTouchPhaseEnded && _pressedIdx < 0) {
                [self triggerPoint:p];
            }
            _activeTouchId = nil;
            _pressedIdx = -1;
            [self setNeedsDisplay:YES];
        }
    }
}

- (void)mouseDown:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self triggerPoint:[self convertPoint:event.locationInWindow fromView:nil]];
}

- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    _pressedIdx = -1;
    [self setNeedsDisplay:YES];
}
@end

// -----------------------------------------------------------------------------
// Liquid Glass Lock Screen Backdrop & Pill Action Bar
// -----------------------------------------------------------------------------
@interface BaldurLockBackdropView : NSView
@property (nonatomic, strong) NSImage *wallpaper;
@property (nonatomic, copy) NSString *dateText;
@property (nonatomic, copy) NSString *timeText;
@property (nonatomic, copy) NSString *userText;
@property (nonatomic, copy) NSString *bannerText;
@property (nonatomic, assign) BOOL bannerError;
@property (nonatomic, assign) NSRect clockRect;
@end

@implementation BaldurLockBackdropView
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    if (_wallpaper) {
        NSSize imgSz = _wallpaper.size;
        CGFloat sx = b.size.width / MAX(1.0, imgSz.width);
        CGFloat sy = b.size.height / MAX(1.0, imgSz.height);
        CGFloat scale = MAX(sx, sy);
        CGFloat dw = imgSz.width * scale;
        CGFloat dh = imgSz.height * scale;
        NSRect dst = NSMakeRect((b.size.width - dw) * 0.5, (b.size.height - dh) * 0.5, dw, dh);
        [_wallpaper drawInRect:dst fromRect:NSZeroRect operation:NSCompositingOperationCopy fraction:1.0 respectFlipped:YES hints:nil];
    } else {
        NSGradient *grad = [[NSGradient alloc]
            initWithColors:@[
                [NSColor colorWithSRGBRed:0.06 green:0.12 blue:0.22 alpha:1.0],
                [NSColor colorWithSRGBRed:0.10 green:0.20 blue:0.35 alpha:1.0],
                [NSColor colorWithSRGBRed:0.05 green:0.08 blue:0.15 alpha:1.0],
            ]];
        [grad drawInRect:b angle:125.0];
    }
    // Atmospheric dark glass scrim matching iPadOS / OPPO Pad Mini Lock Screen
    [[NSColor colorWithWhite:0.0 alpha:0.36] setFill];
    NSRectFillUsingOperation(b, NSCompositingOperationSourceOver);

    // Date + bold time + user pill inside _clockRect
    NSRect cr = _clockRect;
    if (cr.size.width > 40.0) {
        NSDictionary *da = @{
            NSFontAttributeName: [NSFont systemFontOfSize:17.0 weight:NSFontWeightMedium],
            NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.88],
        };
        NSSize dsz = [_dateText ?: @"" sizeWithAttributes:da];
        [_dateText ?: @"" drawAtPoint:NSMakePoint(round(NSMidX(cr) - dsz.width * 0.5), cr.origin.y) withAttributes:da];

        NSFont *timeFont = [NSFont monospacedDigitSystemFontOfSize:72.0 weight:NSFontWeightBold];
        NSDictionary *ta = @{
            NSFontAttributeName: timeFont,
            NSForegroundColorAttributeName: [NSColor whiteColor],
        };
        NSSize tsz = [_timeText ?: @"00:00" sizeWithAttributes:ta];
        [_timeText ?: @"00:00" drawAtPoint:NSMakePoint(round(NSMidX(cr) - tsz.width * 0.5), cr.origin.y + dsz.height + 2.0)
                            withAttributes:ta];

        // User capsule pill
        NSString *u = _userText ?: NSUserName();
        NSDictionary *ua = @{
            NSFontAttributeName: [NSFont systemFontOfSize:13.0 weight:NSFontWeightMedium],
            NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.94],
        };
        NSSize usz = [u sizeWithAttributes:ua];
        CGFloat pillW = usz.width + 38.0, pillH = 28.0;
        NSRect pr = NSMakeRect(round(NSMidX(cr) - pillW * 0.5), cr.origin.y + dsz.height + tsz.height + 8.0, pillW, pillH);
        NSBezierPath *pp = [NSBezierPath bezierPathWithRoundedRect:pr xRadius:14.0 yRadius:14.0];
        [[NSColor colorWithWhite:1.0 alpha:0.15] setFill];
        [pp fill];
        [[NSColor colorWithWhite:1.0 alpha:0.26] setStroke];
        pp.lineWidth = 0.85;
        [pp stroke];
        NSImage *lockImg = baldurSymbolImage(@"lock.fill", 11.0, NSFontWeightMedium, [NSColor whiteColor]);
        if (lockImg) {
            [lockImg drawInRect:NSMakeRect(pr.origin.x + 12.0, round(NSMidY(pr) - lockImg.size.height * 0.5),
                                           lockImg.size.width, lockImg.size.height)
                       fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
        }
        [u drawAtPoint:NSMakePoint(pr.origin.x + 28.0, round(NSMidY(pr) - usz.height * 0.5)) withAttributes:ua];

        if (_bannerText.length > 0) {
            NSDictionary *ba = @{
                NSFontAttributeName: [NSFont systemFontOfSize:12.5 weight:NSFontWeightMedium],
                NSForegroundColorAttributeName: _bannerError
                    ? [NSColor colorWithSRGBRed:1.0 green:0.46 blue:0.46 alpha:0.98]
                    : [NSColor colorWithWhite:1.0 alpha:0.78],
            };
            NSSize bsz = [_bannerText sizeWithAttributes:ba];
            [_bannerText drawAtPoint:NSMakePoint(round(NSMidX(cr) - bsz.width * 0.5), NSMaxY(pr) + 12.0)
                      withAttributes:ba];
        }
    }
}
@end

// Bottom floating glass toolbar on Lock Screen (Mode Switch | Left/Center/Right | System Password)
@class BaldurLockBarView;
@interface BaldurLockBarTouchGR : NSGestureRecognizer
@property (nonatomic, weak) BaldurLockBarView *barView;
- (instancetype)initWithBar:(BaldurLockBarView *)bv;
@end

@interface BaldurLockBarView : NSView
@property (nonatomic, assign) BOOL canSwitchMode;
@property (nonatomic, copy) NSString *activeMode; // @"pin", @"pattern", @"password"
@property (nonatomic, copy) NSString *handedness; // @"left", @"center", @"right"
@property (nonatomic, copy) void (^onToggleQuickMode)(void);
@property (nonatomic, copy) void (^onHandednessChanged)(NSString *handedness);
@property (nonatomic, copy) void (^onToggleSystemPassword)(void);
- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase;
@end

@implementation BaldurLockBarTouchGR
- (instancetype)initWithBar:(BaldurLockBarView *)bv {
    self = [super initWithTarget:nil action:nil];
    if (self) {
        _barView = bv;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.delaysPrimaryMouseButtonEvents = NO;
    }
    return self;
}
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [self.barView handleTouch:event phase:NSTouchPhaseBegan];
    self.state = NSGestureRecognizerStateEnded;
}
@end

@implementation BaldurLockBarView {
    NSRect _modeBtnRect;
    NSRect _handRects[3];
    NSRect _sysPwBtnRect;
    NSTimeInterval _lastDirectTouchTime;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        [self addGestureRecognizer:[[BaldurLockBarTouchGR alloc] initWithBar:self]];
    }
    return self;
}
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }

- (void)layoutBar {
    NSRect b = self.bounds;
    CGFloat h = 38.0;
    CGFloat y = round((b.size.height - h) * 0.5);
    CGFloat modeW = _canSwitchMode ? 114.0 : 0.0;
    CGFloat handW = 114.0;
    CGFloat sysW  = 132.0;
    CGFloat gap   = 12.0;
    CGFloat total = (modeW > 0 ? modeW + gap : 0.0) + handW + gap + sysW;
    CGFloat x = round((b.size.width - total) * 0.5);
    if (modeW > 0) {
        _modeBtnRect = NSMakeRect(x, y, modeW, h);
        x += modeW + gap;
    } else {
        _modeBtnRect = NSZeroRect;
    }
    CGFloat segW = handW / 3.0;
    for (int i = 0; i < 3; ++i) {
        _handRects[i] = NSMakeRect(x + i * segW, y, segW, h);
    }
    x += handW + gap;
    _sysPwBtnRect = NSMakeRect(x, y, sysW, h);
}

- (void)drawGlassPill:(NSRect)r active:(BOOL)active symbol:(NSString *)sym title:(NSString *)title {
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:r.size.height * 0.5 yRadius:r.size.height * 0.5];
    [(active ? [baldurAccentBlue() colorWithAlphaComponent:0.86] : [NSColor colorWithWhite:1.0 alpha:0.15]) setFill];
    [p fill];
    [[NSColor colorWithWhite:1.0 alpha:(active ? 0.38 : 0.25)] setStroke];
    p.lineWidth = 0.85;
    [p stroke];

    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:12.5 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor whiteColor],
    };
    NSSize tsz = title.length ? [title sizeWithAttributes:ta] : NSZeroSize;
    NSImage *img = sym ? baldurSymbolImage(sym, 13.0, NSFontWeightMedium, [NSColor whiteColor]) : nil;
    CGFloat contentW = (img ? img.size.width + (title.length ? 6.0 : 0.0) : 0.0) + tsz.width;
    CGFloat cx = round(NSMidX(r) - contentW * 0.5);
    if (img) {
        [img drawInRect:NSMakeRect(cx, round(NSMidY(r) - img.size.height * 0.5), img.size.width, img.size.height)
               fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
        cx += img.size.width + 6.0;
    }
    if (title.length) {
        [title drawAtPoint:NSMakePoint(cx, round(NSMidY(r) - tsz.height * 0.5)) withAttributes:ta];
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self layoutBar];
    if (_canSwitchMode) {
        BOOL inPattern = [_activeMode isEqualToString:@"pattern"];
        [self drawGlassPill:_modeBtnRect
                     active:NO
                     symbol:inPattern ? @"number.circle" : @"circle.grid.3x3.fill"
                      title:inPattern ? @"PIN Unlock" : @"Pattern Unlock"];
    }

    // 3-way Handedness segmented capsule
    NSRect handBox = NSUnionRect(_handRects[0], _handRects[2]);
    NSBezierPath *hb = [NSBezierPath bezierPathWithRoundedRect:handBox xRadius:handBox.size.height * 0.5 yRadius:handBox.size.height * 0.5];
    [[NSColor colorWithWhite:1.0 alpha:0.14] setFill];
    [hb fill];
    [[NSColor colorWithWhite:1.0 alpha:0.24] setStroke];
    hb.lineWidth = 0.85;
    [hb stroke];
    NSArray<NSString *> *hKeys = @[ @"left", @"center", @"right" ];
    NSArray<NSString *> *hSyms = @[ @"arrow.left.to.line", @"align.horizontal.center.fill", @"arrow.right.to.line" ];
    for (int i = 0; i < 3; ++i) {
        BOOL sel = [_handedness isEqualToString:hKeys[i]];
        if (sel) {
            NSBezierPath *sp = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(_handRects[i], 3.0, 3.0)
                                                               xRadius:16.0 yRadius:16.0];
            [[NSColor colorWithWhite:1.0 alpha:0.28] setFill];
            [sp fill];
        }
        NSImage *img = baldurSymbolImage(hSyms[i], 12.5, NSFontWeightMedium,
                                         [NSColor colorWithWhite:1.0 alpha:(sel ? 1.0 : 0.72)]);
        if (img) {
            [img drawInRect:NSMakeRect(round(NSMidX(_handRects[i]) - img.size.width * 0.5),
                                       round(NSMidY(_handRects[i]) - img.size.height * 0.5),
                                       img.size.width, img.size.height)
                   fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
        }
    }

    BOOL inSys = [_activeMode isEqualToString:@"password"];
    [self drawGlassPill:_sysPwBtnRect
                 active:inSys
                 symbol:inSys ? @"arrow.uturn.backward" : @"key.fill"
                  title:inSys ? @"Back to Touch Unlock" : @"Use System Password"];
}

- (void)fireAt:(NSPoint)p {
    [self layoutBar];
    if (_canSwitchMode && NSPointInRect(p, _modeBtnRect)) {
        if (self.onToggleQuickMode) self.onToggleQuickMode();
        return;
    }
    NSArray<NSString *> *hKeys = @[ @"left", @"center", @"right" ];
    for (int i = 0; i < 3; ++i) {
        if (NSPointInRect(p, _handRects[i])) {
            if (self.onHandednessChanged) self.onHandednessChanged(hKeys[i]);
            return;
        }
    }
    if (NSPointInRect(p, _sysPwBtnRect)) {
        if (self.onToggleSystemPassword) self.onToggleSystemPassword();
    }
}

- (void)handleTouch:(NSEvent *)event phase:(NSTouchPhase)phase {
    if (phase != NSTouchPhaseBegan) return;
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSTouch *t = [[event touchesMatchingPhase:phase inView:self] anyObject];
    if (t) [self fireAt:[t locationInView:self]];
}

- (void)mouseDown:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self fireAt:[self convertPoint:event.locationInWindow fromView:nil]];
}
@end

// Fullscreen keyable lock window that routes physical keyboard events cleanly
@interface BaldurLockWindow : NSPanel
@property (nonatomic, copy) BOOL (^onKeyDown)(NSEvent *event);
@end
@implementation BaldurLockWindow
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return YES; }
- (void)keyDown:(NSEvent *)event {
    if (self.onKeyDown && self.onKeyDown(event)) return;
    [super keyDown:event];
}
@end

// -----------------------------------------------------------------------------
// Fullscreen Liquid Glass Touch Lock Screen Controller
// -----------------------------------------------------------------------------
@interface BaldurLockScreenController : NSObject
@property (nonatomic, strong) BaldurUnlockStore *store;
@property (nonatomic, readonly) BOOL locked;
@property (nonatomic, copy) void (^onLockStateChanged)(BOOL locked);
- (instancetype)initWithStore:(BaldurUnlockStore *)store;
- (void)lockNow;
- (void)relayoutForScreenChange;
@end

@implementation BaldurLockScreenController {
    BaldurLockWindow *_win;
    BaldurLockBackdropView *_backdrop;
    BaldurPinPadView *_pinView;
    BaldurPatternGridView *_patternView;
    BaldurLockSysPassView *_sysPassView;
    BaldurLockBarView *_barView;
    NSTimer *_clockTimer;
    NSString *_activeMode; // @"pin", @"pattern", @"password"
    NSMutableString *_pinBuffer;
}

- (instancetype)initWithStore:(BaldurUnlockStore *)store {
    self = [super init];
    if (self) {
        _store = store;
        _pinBuffer = [NSMutableString string];
    }
    return self;
}

- (BOOL)locked { return _win != nil && _win.isVisible; }

- (NSString *)initialModeForStore {
    BaldurLockoutDecision d = [_store currentLockoutDecision];
    if (d.forceNativePassword) return @"password";
    if ([_store.defaultMode isEqualToString:@"pattern"] && _store.patternEnabled) return @"pattern";
    if (_store.pinEnabled) return @"pin";
    if (_store.patternEnabled) return @"pattern";
    return @"password";
}

- (void)updateClockAndLockout {
    if (!_backdrop) return;
    NSDate *now = [NSDate date];
    NSDateFormatter *df = [[NSDateFormatter alloc] init];
    df.locale = [NSLocale localeWithLocaleIdentifier:@"zh_CN"];
    df.dateFormat = @"EEEE, MMM d";
    _backdrop.dateText = [df stringFromDate:now];

    NSDateFormatter *tf = [[NSDateFormatter alloc] init];
    tf.dateFormat = @"HH:mm";
    _backdrop.timeText = [tf stringFromDate:now];
    _backdrop.userText = NSUserName();

    BaldurLockoutDecision d = [_store currentLockoutDecision];
    if (d.forceNativePassword) {
        _backdrop.bannerText = @"Too many failed attempts · Use macOS system password";
        _backdrop.bannerError = YES;
        _pinView.disabled = YES;
        _patternView.disabled = YES;
        if (![_activeMode isEqualToString:@"password"]) {
            _activeMode = @"password";
            [self applyActiveModeVisibility];
        }
    } else if (!d.allowed && d.cooldownRemaining > 0) {
        _backdrop.bannerText = [NSString stringWithFormat:@"Try again in %us, or use system password", d.cooldownRemaining];
        _backdrop.bannerError = YES;
        _pinView.disabled = YES;
        _patternView.disabled = YES;
    } else {
        _pinView.disabled = NO;
        _patternView.disabled = NO;
        if (_backdrop.bannerError && !_sysPassView.errorHighlight) {
            _backdrop.bannerText = nil;
            _backdrop.bannerError = NO;
        }
    }
    [_backdrop setNeedsDisplay:YES];
    [_pinView setNeedsDisplay:YES];
    [_patternView setNeedsDisplay:YES];
}

- (void)applyActiveModeVisibility {
    _pinView.hidden = ![_activeMode isEqualToString:@"pin"];
    _patternView.hidden = ![_activeMode isEqualToString:@"pattern"];
    _sysPassView.hidden = ![_activeMode isEqualToString:@"password"];
    _barView.activeMode = _activeMode;
    _barView.canSwitchMode = (_store.pinEnabled && _store.patternEnabled);
    _barView.handedness = _store.handedness;
    [_barView setNeedsDisplay:YES];
}

- (void)layoutSubviewsForBounds:(NSRect)b {
    BOOL landscape = (b.size.width > b.size.height);
    CGFloat barH = 54.0;
    _barView.frame = NSMakeRect(0, b.size.height - barH - 20.0, b.size.width, barH);

    CGFloat pinW = 266.0, pinH = 368.0;
    CGFloat patS = 268.0;
    CGFloat sysW = MIN(460.0, b.size.width - 32.0), sysH = 296.0;

    if (landscape) {
        CGFloat clockW = 300.0, clockH = 180.0;
        CGFloat cy = round((b.size.height - barH - clockH) * 0.5) - 10.0;
        CGFloat rightAreaX = b.size.width * 0.52;
        CGFloat leftAreaX = b.size.width * 0.08;
        CGFloat padCenterX = rightAreaX + (b.size.width * 0.40) * 0.5;
        CGFloat clockX = leftAreaX + (b.size.width * 0.38 - clockW) * 0.5;

        if ([_store.handedness isEqualToString:@"left"]) {
            padCenterX = b.size.width * 0.28;
            clockX = b.size.width * 0.56 + (b.size.width * 0.36 - clockW) * 0.5;
        } else if ([_store.handedness isEqualToString:@"center"]) {
            clockX = round(b.size.width * 0.25 - clockW * 0.5);
            padCenterX = round(b.size.width * 0.70);
        }
        _backdrop.clockRect = NSMakeRect(MAX(16.0, clockX), MAX(40.0, cy), clockW, clockH);

        CGFloat usableH = b.size.height - barH - 36.0;
        CGFloat sysX = MAX(16.0, MIN(b.size.width - sysW - 16.0, round(padCenterX - sysW * 0.5)));
        _pinView.frame = NSMakeRect(round(padCenterX - pinW * 0.5), round((usableH - pinH) * 0.5) + 12.0, pinW, pinH);
        _patternView.frame = NSMakeRect(round(padCenterX - patS * 0.5), round((usableH - patS) * 0.5) + 12.0, patS, patS);
        _sysPassView.frame = NSMakeRect(sysX, round((usableH - sysH) * 0.5) + 12.0, sysW, sysH);
    } else {
        CGFloat clockW = MIN(340.0, b.size.width - 32.0), clockH = 164.0;
        _backdrop.clockRect = NSMakeRect(round((b.size.width - clockW) * 0.5), 54.0, clockW, clockH);

        CGFloat padCenterX = b.size.width * 0.5;
        if ([_store.handedness isEqualToString:@"left"]) padCenterX = MAX(pinW * 0.5 + 18.0, b.size.width * 0.36);
        else if ([_store.handedness isEqualToString:@"right"]) padCenterX = MIN(b.size.width - pinW * 0.5 - 18.0, b.size.width * 0.64);

        CGFloat padTop = 248.0;
        CGFloat maxPadH = MAX(220.0, b.size.height - padTop - barH - 32.0);
        CGFloat adjPinH = MIN(pinH, maxPadH);
        CGFloat adjPatS = MIN(patS, maxPadH);
        CGFloat adjSysH = MIN(sysH, maxPadH);
        _pinView.frame = NSMakeRect(round(padCenterX - pinW * 0.5), padTop, pinW, adjPinH);
        _patternView.frame = NSMakeRect(round(padCenterX - adjPatS * 0.5), padTop + 20.0, adjPatS, adjPatS);
        _sysPassView.frame = NSMakeRect(round((b.size.width - sysW) * 0.5), padTop + 16.0, sysW, adjSysH);
    }
    [_backdrop setNeedsDisplay:YES];
}

- (void)relayoutForScreenChange {
    if (!_win) return;
    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    if (!scr) return;
    [_win setFrame:scr.frame display:YES];
    [self layoutSubviewsForBounds:_win.contentView.bounds];
}

- (void)unlockSuccess {
    oskLog("BaldurLockScreen: unlocked cleanly");
    [_clockTimer invalidate];
    _clockTimer = nil;
    [_pinBuffer setString:@""];
    [_sysPassView clearBuffer];

    BaldurLockWindow *w = _win;
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.18;
        w.animator.alphaValue = 0.0;
    } completionHandler:^{
        [w orderOut:nil];
        self->_pinView = nil;
        self->_patternView = nil;
        self->_sysPassView = nil;
        self->_barView = nil;
        self->_backdrop = nil;
        self->_win = nil; // Torn down completely -> 0% idle CPU & RAM when unlocked
        if (self.onLockStateChanged) self.onLockStateChanged(NO);
    }];
}

- (void)handlePinDigit:(NSString *)digit {
    if (_pinBuffer.length >= (NSUInteger)_store.pinLength) return;
    [_pinBuffer appendString:digit];
    _pinView.enteredLength = (NSInteger)_pinBuffer.length;
    [_pinView setNeedsDisplay:YES];

    if (_pinBuffer.length == (NSUInteger)_store.pinLength) {
        NSString *attempt = [_pinBuffer copy];
        BaldurLockoutDecision d;
        BOOL ok = [_store verifyPin:attempt decisionOut:&d];
        if (ok) {
            [self unlockSuccess];
        } else {
            [_pinBuffer setString:@""];
            _pinView.enteredLength = 0;
            [_pinView flashError];
            if (d.forceNativePassword) {
                _backdrop.bannerText = @"Too many failed attempts · Use macOS system password";
                _backdrop.bannerError = YES;
                _activeMode = @"password";
                [self applyActiveModeVisibility];
            } else if (!d.allowed) {
                _backdrop.bannerText = [NSString stringWithFormat:@"Try again in %us, or use system password", d.cooldownRemaining];
                _backdrop.bannerError = YES;
            } else {
                _backdrop.bannerText = [NSString stringWithFormat:@"Incorrect PIN (%u attempts left)", d.triesUntilNextLock];
                _backdrop.bannerError = YES;
            }
            [_backdrop setNeedsDisplay:YES];
        }
    }
}

- (void)handlePattern:(NSString *)pattern nodeCount:(int)cnt {
    if (cnt < 4 || !pattern) {
        [_patternView flashError];
        _backdrop.bannerText = @"Connect at least 4 dots";
        _backdrop.bannerError = YES;
        [_backdrop setNeedsDisplay:YES];
        return;
    }
    BaldurLockoutDecision d;
    BOOL ok = [_store verifyPatternString:pattern decisionOut:&d];
    if (ok) {
        [self unlockSuccess];
    } else {
        [_patternView flashError];
        if (d.forceNativePassword) {
            _backdrop.bannerText = @"Too many failed attempts · Use macOS system password";
            _backdrop.bannerError = YES;
            _activeMode = @"password";
            [self applyActiveModeVisibility];
        } else if (!d.allowed) {
            _backdrop.bannerText = [NSString stringWithFormat:@"Try again in %us, or use system password", d.cooldownRemaining];
            _backdrop.bannerError = YES;
        } else {
            _backdrop.bannerText = [NSString stringWithFormat:@"Incorrect pattern (%u attempts left)", d.triesUntilNextLock];
            _backdrop.bannerError = YES;
        }
        [_backdrop setNeedsDisplay:YES];
    }
}

- (void)handleSystemPasswordSubmit:(NSString *)password {
    _sysPassView.verifying = YES;
    _sysPassView.statusText = @"Verifying password…";
    _sysPassView.errorHighlight = NO;
    [_sysPassView setNeedsDisplay:YES];
    __weak typeof(self) weakSelf = self;
    [_store verifySystemPassword:password completion:^(BOOL ok, NSString *errMsg) {
        BaldurLockScreenController *s = weakSelf;
        if (!s || !s->_win) return;
        s->_sysPassView.verifying = NO;
        if (ok) {
            [s unlockSuccess];
        } else {
            [s->_sysPassView flashError:errMsg ?: @"Incorrect system password"];
        }
    }];
}

- (BOOL)handleHardwareKeyEvent:(NSEvent *)event {
    NSString *chars = event.charactersIgnoringModifiers;
    unsigned short kc = event.keyCode;
    if ([_activeMode isEqualToString:@"pin"]) {
        if (kc == 51 && _pinBuffer.length > 0) { // Backspace
            [_pinBuffer deleteCharactersInRange:NSMakeRange(_pinBuffer.length - 1, 1)];
            _pinView.enteredLength = (NSInteger)_pinBuffer.length;
            [_pinView setNeedsDisplay:YES];
            return YES;
        }
        if (kc == 53) { // Esc clears
            [_pinBuffer setString:@""];
            _pinView.enteredLength = 0;
            [_pinView setNeedsDisplay:YES];
            return YES;
        }
        if (chars.length == 1) {
            unichar c = [chars characterAtIndex:0];
            if (c >= '0' && c <= '9') {
                [self handlePinDigit:[NSString stringWithCharacters:&c length:1]];
                return YES;
            }
        }
        return YES;
    } else if ([_activeMode isEqualToString:@"password"]) {
        if (kc == 51) { [_sysPassView backspace]; return YES; }
        if (kc == 36 || kc == 76) { [_sysPassView submitCurrent]; return YES; }
        if (kc == 53) { [_sysPassView clearBuffer]; return YES; }
        NSString *typed = event.characters;
        if (typed.length > 0) {
            unichar c = [typed characterAtIndex:0];
            if (c >= 0x20 && c < 0x7f) {
                [_sysPassView appendCharacter:typed];
                return YES;
            }
        }
        return YES;
    }
    return YES;
}

- (void)lockNow {
    if (self.locked) return;
    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect frame = scr ? scr.frame : NSMakeRect(0, 0, 952, 1520);

    _activeMode = [self initialModeForStore];
    [_pinBuffer setString:@""];

    _win = [[BaldurLockWindow alloc] initWithContentRect:frame
                                               styleMask:NSWindowStyleMaskBorderless
                                                 backing:NSBackingStoreBuffered
                                                   defer:NO];
    _win.opaque = YES;
    _win.backgroundColor = [NSColor blackColor];
    _win.hasShadow = NO;
    _win.hidesOnDeactivate = NO;
    _win.canBecomeVisibleWithoutLogin = YES;
    _win.level = CGShieldingWindowLevel() + 2;
    _win.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces
                            | NSWindowCollectionBehaviorStationary
                            | NSWindowCollectionBehaviorFullScreenAuxiliary
                            | NSWindowCollectionBehaviorIgnoresCycle;

    _backdrop = [[BaldurLockBackdropView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
    _backdrop.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _backdrop.wallpaper = baldurRenderBlurredWallpaper(scr);
    _win.contentView = _backdrop;

    __weak typeof(self) weakSelf = self;
    _win.onKeyDown = ^BOOL(NSEvent *ev) {
        return [weakSelf handleHardwareKeyEvent:ev];
    };

    _pinView = [[BaldurPinPadView alloc] initWithFrame:NSZeroRect];
    _pinView.targetLength = _store.pinLength;
    _pinView.showPatternSwitch = _store.patternEnabled;
    _pinView.promptText = [NSString stringWithFormat:@"Enter %ld-Digit PIN to Unlock", (long)_store.pinLength];
    _pinView.onDigitPressed = ^(NSString *digit) { [weakSelf handlePinDigit:digit]; };
    _pinView.onBackspacePressed = ^{
        BaldurLockScreenController *s = weakSelf;
        if (!s || s->_pinBuffer.length == 0) return;
        [s->_pinBuffer deleteCharactersInRange:NSMakeRange(s->_pinBuffer.length - 1, 1)];
        s->_pinView.enteredLength = (NSInteger)s->_pinBuffer.length;
        [s->_pinView setNeedsDisplay:YES];
    };
    _pinView.onSwitchToPattern = ^{
        BaldurLockScreenController *s = weakSelf;
        if (!s || !s->_store.patternEnabled) return;
        s->_activeMode = @"pattern";
        [s applyActiveModeVisibility];
    };
    [_backdrop addSubview:_pinView];

    _patternView = [[BaldurPatternGridView alloc] initWithFrame:NSZeroRect];
    _patternView.hideTrail = _store.hidePattern;
    _patternView.onPatternCompleted = ^(NSString *pat, int cnt) { [weakSelf handlePattern:pat nodeCount:cnt]; };
    [_backdrop addSubview:_patternView];

    _sysPassView = [[BaldurLockSysPassView alloc] initWithFrame:NSZeroRect];
    _sysPassView.onSubmit = ^(NSString *pw) { [weakSelf handleSystemPasswordSubmit:pw]; };
    [_backdrop addSubview:_sysPassView];

    _barView = [[BaldurLockBarView alloc] initWithFrame:NSZeroRect];
    _barView.onToggleQuickMode = ^{
        BaldurLockScreenController *s = weakSelf;
        if (!s) return;
        if ([s->_activeMode isEqualToString:@"pin"] && s->_store.patternEnabled) s->_activeMode = @"pattern";
        else if (s->_store.pinEnabled) s->_activeMode = @"pin";
        else if (s->_store.patternEnabled) s->_activeMode = @"pattern";
        [s applyActiveModeVisibility];
    };
    _barView.onHandednessChanged = ^(NSString *hd) {
        BaldurLockScreenController *s = weakSelf;
        if (!s) return;
        s->_store.handedness = hd;
        [s->_store save];
        s->_barView.handedness = hd;
        [s layoutSubviewsForBounds:s->_backdrop.bounds];
        [s->_barView setNeedsDisplay:YES];
    };
    _barView.onToggleSystemPassword = ^{
        BaldurLockScreenController *s = weakSelf;
        if (!s) return;
        if ([s->_activeMode isEqualToString:@"password"]) {
            BaldurLockoutDecision d = [s->_store currentLockoutDecision];
            if (!d.forceNativePassword && s->_store.hasConfiguredUnlock) {
                s->_activeMode = ([s->_store.defaultMode isEqualToString:@"pattern"] && s->_store.patternEnabled) ? @"pattern" : @"pin";
            }
        } else {
            s->_activeMode = @"password";
        }
        [s applyActiveModeVisibility];
    };
    [_backdrop addSubview:_barView];

    [self layoutSubviewsForBounds:_backdrop.bounds];
    [self applyActiveModeVisibility];
    [self updateClockAndLockout];

    _win.alphaValue = 0.0;
    [NSApp activateIgnoringOtherApps:YES];
    [_win makeKeyAndOrderFront:nil];
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.16;
        self->_win.animator.alphaValue = 1.0;
    } completionHandler:nil];

    [_clockTimer invalidate];
    _clockTimer = [NSTimer scheduledTimerWithTimeInterval:1.0 repeats:YES block:^(NSTimer *t) {
        (void)t;
        [weakSelf updateClockAndLockout];
    }];

    oskLog("BaldurLockScreen: locked (mode=%s)", _activeMode.UTF8String);
    if (self.onLockStateChanged) self.onLockStateChanged(YES);
}
@end

// -----------------------------------------------------------------------------
// Liquid Glass Touch Unlock Setup Sheet (Configure PIN, 9-Dot Pattern, Wake Lock)
// Lazily instantiated on demand and destroyed (nil) on close -> 0% idle CPU.
// -----------------------------------------------------------------------------
@interface BaldurUnlockSetupController : NSObject <NSWindowDelegate>
@property (nonatomic, strong) BaldurUnlockStore *store;
@property (nonatomic, copy) void (^onConfigChanged)(void);
@property (nonatomic, copy) void (^onTestLockRequested)(void);
- (instancetype)initWithStore:(BaldurUnlockStore *)store;
- (void)show;
- (void)close;
@end

@implementation BaldurUnlockSetupController {
    NSPanel *_win;
    NSVisualEffectView *_glass;
    NSView *_container;
    NSSwitch *_enableSwitch;
    NSSwitch *_wakeSwitch;
    NSSwitch *_hideTrailSwitch;
    NSSegmentedControl *_defaultSeg;
    NSTextField *_pinStatusLbl;
    NSTextField *_patStatusLbl;
    NSTextField *_stageHintLbl;
    BaldurPinPadView *_pinSetupPad;
    BaldurPatternGridView *_patSetupGrid;
    int _enrollMode; // 0=overview, 1=pin-enter, 2=pin-confirm, 3=pat-enter, 4=pat-confirm
    NSString *_firstSecret;
    NSMutableString *_pinDraft;
}

- (instancetype)initWithStore:(BaldurUnlockStore *)store {
    self = [super init];
    if (self) {
        _store = store;
        _pinDraft = [NSMutableString string];
    }
    return self;
}

- (NSTextField *)makeLabel:(NSString *)text size:(CGFloat)pt weight:(NSFontWeight)w alpha:(CGFloat)a frame:(NSRect)r {
    NSTextField *tf = [NSTextField labelWithString:text];
    tf.frame = r;
    tf.font = [NSFont systemFontOfSize:pt weight:w];
    tf.textColor = [NSColor colorWithWhite:1.0 alpha:a];
    tf.backgroundColor = [NSColor clearColor];
    tf.bordered = NO;
    tf.editable = NO;
    return tf;
}

- (void)refreshState {
    if (!_win) return;
    _enableSwitch.state = _store.enabled ? NSControlStateValueOn : NSControlStateValueOff;
    _enableSwitch.enabled = _store.hasConfiguredUnlock;
    _wakeSwitch.state = _store.lockOnWake ? NSControlStateValueOn : NSControlStateValueOff;
    _hideTrailSwitch.state = _store.hidePattern ? NSControlStateValueOn : NSControlStateValueOff;
    _defaultSeg.selectedSegment = [_store.defaultMode isEqualToString:@"pattern"] ? 1 : 0;
    _pinStatusLbl.stringValue = _store.pinEnabled
        ? [NSString stringWithFormat:@"Set (%ld-digit)", (long)_store.pinLength]
        : @"Not set";
    _patStatusLbl.stringValue = _store.patternEnabled ? @"Set" : @"Not set";

    BOOL inPin = (_enrollMode == 1 || _enrollMode == 2);
    BOOL inPat = (_enrollMode == 3 || _enrollMode == 4);
    _pinSetupPad.hidden = !inPin;
    _patSetupGrid.hidden = !inPat;
    if (inPin) {
        _stageHintLbl.stringValue = (_enrollMode == 1) ? @"Enter a new 4-digit PIN" : @"Re-enter your 4-digit PIN to confirm";
        _pinSetupPad.promptText = _stageHintLbl.stringValue;
        _pinSetupPad.enteredLength = (NSInteger)_pinDraft.length;
        [_pinSetupPad setNeedsDisplay:YES];
    } else if (inPat) {
        _stageHintLbl.stringValue = (_enrollMode == 3) ? @"Draw a 9-dot pattern (min 4 dots)" : @"Redraw the pattern to confirm";
    } else {
        _stageHintLbl.stringValue = @"Stored locally with salted PBKDF2-SHA256. System password always works.";
    }
    if (self.onConfigChanged) self.onConfigChanged();
}

- (void)show {
    if (_win) {
        [NSApp activateIgnoringOtherApps:YES];
        [_win makeKeyAndOrderFront:nil];
        [self refreshState];
        return;
    }

    _enrollMode = 0;
    _firstSecret = nil;
    [_pinDraft setString:@""];

    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
    CGFloat w = 392.0, h = MIN(610.0, vf.size.height - 40.0);
    NSRect f = NSMakeRect(round(vf.origin.x + (vf.size.width - w) * 0.5),
                          round(vf.origin.y + (vf.size.height - h) * 0.5), w, h);

    NSVisualEffectView *g = nil;
    _win = baldurMakeGlassPanel(f, 22.0, YES, &g);
    _win.delegate = self;
    _win.level = NSPopUpMenuWindowLevel + 2;
    _glass = g;
    _glass.state = NSVisualEffectStateActive;

    // Flipped container
    NSView *cv = [[NSView alloc] initWithFrame:g.bounds];
    cv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    cv.wantsLayer = YES;
    cv.layer.backgroundColor = [NSColor colorWithSRGBRed:0.08 green:0.10 blue:0.14 alpha:0.84].CGColor;
    [g addSubview:cv];
    _container = cv;

    // Coordinate helpers (standard bottom-up NSView coordinates: y from top = h - top)
    CGFloat topY = h - 38.0;
    [cv addSubview:[self makeLabel:@"Touch Unlock Settings" size:16.0 weight:NSFontWeightSemibold alpha:0.98
                             frame:NSMakeRect(18, topY, 220, 24)]];

    NSButton *closeBtn = [NSButton buttonWithTitle:@"Done" target:self action:@selector(close)];
    closeBtn.bezelStyle = NSBezelStyleRounded;
    closeBtn.frame = NSMakeRect(w - 76, topY - 2, 60, 26);
    [cv addSubview:closeBtn];

    // Toggles
    CGFloat rowY = topY - 40.0;
    [cv addSubview:[self makeLabel:@"Enable Touch Unlock" size:13.0 weight:NSFontWeightMedium alpha:0.94
                             frame:NSMakeRect(18, rowY, 220, 20)]];
    _enableSwitch = [[NSSwitch alloc] initWithFrame:NSMakeRect(w - 60, rowY - 2, 42, 24)];
    _enableSwitch.target = self;
    _enableSwitch.action = @selector(toggleEnabled:);
    [cv addSubview:_enableSwitch];

    rowY -= 34.0;
    [cv addSubview:[self makeLabel:@"Lock Automatically on Wake" size:13.0 weight:NSFontWeightMedium alpha:0.90
                             frame:NSMakeRect(18, rowY, 240, 20)]];
    _wakeSwitch = [[NSSwitch alloc] initWithFrame:NSMakeRect(w - 60, rowY - 2, 42, 24)];
    _wakeSwitch.target = self;
    _wakeSwitch.action = @selector(toggleWake:);
    [cv addSubview:_wakeSwitch];

    rowY -= 34.0;
    [cv addSubview:[self makeLabel:@"Privacy Mode (Hide Pattern Line)" size:13.0 weight:NSFontWeightMedium alpha:0.90
                             frame:NSMakeRect(18, rowY, 240, 20)]];
    _hideTrailSwitch = [[NSSwitch alloc] initWithFrame:NSMakeRect(w - 60, rowY - 2, 42, 24)];
    _hideTrailSwitch.target = self;
    _hideTrailSwitch.action = @selector(toggleHideTrail:);
    [cv addSubview:_hideTrailSwitch];

    rowY -= 38.0;
    [cv addSubview:[self makeLabel:@"Default Unlock Method" size:13.0 weight:NSFontWeightMedium alpha:0.90
                             frame:NSMakeRect(18, rowY + 2, 130, 20)]];
    _defaultSeg = [NSSegmentedControl segmentedControlWithLabels:@[ @"4-Digit PIN", @"9-Dot Pattern" ]
                                                    trackingMode:NSSegmentSwitchTrackingSelectOne
                                                          target:self
                                                          action:@selector(changeDefaultMode:)];
    _defaultSeg.frame = NSMakeRect(w - 196, rowY, 178, 24);
    [cv addSubview:_defaultSeg];

    // PIN / Pattern config buttons
    rowY -= 44.0;
    [cv addSubview:[self makeLabel:@"4-Digit PIN:" size:13.0 weight:NSFontWeightMedium alpha:0.92
                             frame:NSMakeRect(18, rowY + 3, 76, 20)]];
    _pinStatusLbl = [self makeLabel:@"Not set" size:12.0 weight:NSFontWeightRegular alpha:0.70
                              frame:NSMakeRect(92, rowY + 3, 108, 20)];
    [cv addSubview:_pinStatusLbl];
    NSButton *setPinBtn = [NSButton buttonWithTitle:@"Set PIN" target:self action:@selector(startEnrollPin:)];
    setPinBtn.bezelStyle = NSBezelStyleRounded;
    setPinBtn.frame = NSMakeRect(w - 166, rowY, 82, 26);
    [cv addSubview:setPinBtn];
    NSButton *clrPinBtn = [NSButton buttonWithTitle:@"Clear" target:self action:@selector(clearPinAction:)];
    clrPinBtn.bezelStyle = NSBezelStyleRounded;
    clrPinBtn.frame = NSMakeRect(w - 78, rowY, 60, 26);
    [cv addSubview:clrPinBtn];

    rowY -= 36.0;
    [cv addSubview:[self makeLabel:@"9-Dot Pattern:" size:13.0 weight:NSFontWeightMedium alpha:0.92
                             frame:NSMakeRect(18, rowY + 3, 76, 20)]];
    _patStatusLbl = [self makeLabel:@"Not set" size:12.0 weight:NSFontWeightRegular alpha:0.70
                              frame:NSMakeRect(92, rowY + 3, 108, 20)];
    [cv addSubview:_patStatusLbl];
    NSButton *setPatBtn = [NSButton buttonWithTitle:@"Draw Pattern" target:self action:@selector(startEnrollPattern:)];
    setPatBtn.bezelStyle = NSBezelStyleRounded;
    setPatBtn.frame = NSMakeRect(w - 166, rowY, 82, 26);
    [cv addSubview:setPatBtn];
    NSButton *clrPatBtn = [NSButton buttonWithTitle:@"Clear" target:self action:@selector(clearPatternAction:)];
    clrPatBtn.bezelStyle = NSBezelStyleRounded;
    clrPatBtn.frame = NSMakeRect(w - 78, rowY, 60, 26);
    [cv addSubview:clrPatBtn];

    // Hint label + inline enrollment area
    rowY -= 30.0;
    _stageHintLbl = [self makeLabel:@"" size:11.5 weight:NSFontWeightMedium alpha:0.78
                              frame:NSMakeRect(18, rowY, w - 36, 22)];
    _stageHintLbl.alignment = NSTextAlignmentCenter;
    [cv addSubview:_stageHintLbl];

    CGFloat padAvailH = MAX(210.0, rowY - 54.0);
    _pinSetupPad = [[BaldurPinPadView alloc] initWithFrame:NSMakeRect(round((w - 250.0) * 0.5), 48.0, 250.0, MIN(290.0, padAvailH))];
    _pinSetupPad.targetLength = 4;
    _pinSetupPad.showPatternSwitch = NO;
    __weak typeof(self) weakSelf = self;
    _pinSetupPad.onDigitPressed = ^(NSString *d) { [weakSelf onEnrollPinDigit:d]; };
    _pinSetupPad.onBackspacePressed = ^{
        BaldurUnlockSetupController *s = weakSelf;
        if (!s || s->_pinDraft.length == 0) return;
        [s->_pinDraft deleteCharactersInRange:NSMakeRange(s->_pinDraft.length - 1, 1)];
        s->_pinSetupPad.enteredLength = (NSInteger)s->_pinDraft.length;
        [s->_pinSetupPad setNeedsDisplay:YES];
    };
    [cv addSubview:_pinSetupPad];

    CGFloat patS = MIN(220.0, padAvailH);
    _patSetupGrid = [[BaldurPatternGridView alloc] initWithFrame:NSMakeRect(round((w - patS) * 0.5), 48.0 + (padAvailH - patS) * 0.5, patS, patS)];
    _patSetupGrid.hideTrail = NO;
    _patSetupGrid.onPatternCompleted = ^(NSString *pat, int cnt) { [weakSelf onEnrollPattern:pat count:cnt]; };
    [cv addSubview:_patSetupGrid];

    // Bottom Test Lock button
    NSButton *testBtn = [NSButton buttonWithTitle:@"Test Lock Screen Now" target:self action:@selector(testLockAction:)];
    testBtn.bezelStyle = NSBezelStyleRounded;
    testBtn.frame = NSMakeRect(round((w - 144.0) * 0.5), 14.0, 144.0, 28.0);
    [cv addSubview:testBtn];

    [self refreshState];
    [NSApp activateIgnoringOtherApps:YES];
    [_win makeKeyAndOrderFront:nil];
}

- (void)toggleEnabled:(NSSwitch *)sw {
    _store.enabled = (sw.state == NSControlStateValueOn) && _store.hasConfiguredUnlock;
    [_store save];
    [self refreshState];
}

- (void)toggleWake:(NSSwitch *)sw {
    _store.lockOnWake = (sw.state == NSControlStateValueOn);
    [_store save];
    [self refreshState];
}

- (void)toggleHideTrail:(NSSwitch *)sw {
    _store.hidePattern = (sw.state == NSControlStateValueOn);
    [_store save];
    [self refreshState];
}

- (void)changeDefaultMode:(NSSegmentedControl *)seg {
    _store.defaultMode = (seg.selectedSegment == 1) ? @"pattern" : @"pin";
    [_store save];
    [self refreshState];
}

- (void)startEnrollPin:(id)sender {
    (void)sender;
    _enrollMode = 1;
    _firstSecret = nil;
    [_pinDraft setString:@""];
    [self refreshState];
}

- (void)clearPinAction:(id)sender {
    (void)sender;
    [_store clearPin];
    _enrollMode = 0;
    [self refreshState];
}

- (void)startEnrollPattern:(id)sender {
    (void)sender;
    _enrollMode = 3;
    _firstSecret = nil;
    [_patSetupGrid resetVisuals];
    [self refreshState];
}

- (void)clearPatternAction:(id)sender {
    (void)sender;
    [_store clearPattern];
    _enrollMode = 0;
    [self refreshState];
}

- (void)onEnrollPinDigit:(NSString *)d {
    if (_enrollMode != 1 && _enrollMode != 2) return;
    if (_pinDraft.length >= 4) return;
    [_pinDraft appendString:d];
    _pinSetupPad.enteredLength = (NSInteger)_pinDraft.length;
    [_pinSetupPad setNeedsDisplay:YES];
    if (_pinDraft.length == 4) {
        if (_enrollMode == 1) {
            _firstSecret = [_pinDraft copy];
            [_pinDraft setString:@""];
            _enrollMode = 2;
            [self refreshState];
        } else {
            if ([_pinDraft isEqualToString:_firstSecret]) {
                [_store setPin:_firstSecret];
                _enrollMode = 0;
                _firstSecret = nil;
                [_pinDraft setString:@""];
                [self refreshState];
                _stageHintLbl.stringValue = @"4-digit PIN saved and enabled";
            } else {
                [_pinDraft setString:@""];
                _pinSetupPad.enteredLength = 0;
                [_pinSetupPad flashError];
                _enrollMode = 1;
                _firstSecret = nil;
                _stageHintLbl.stringValue = @"PINs did not match. Enter again.";
            }
        }
    }
}

- (void)onEnrollPattern:(NSString *)pat count:(int)cnt {
    if (_enrollMode != 3 && _enrollMode != 4) return;
    if (cnt < 4 || !pat) {
        [_patSetupGrid flashError];
        _stageHintLbl.stringValue = @"Connect at least 4 dots";
        return;
    }
    if (_enrollMode == 3) {
        _firstSecret = pat;
        _enrollMode = 4;
        [_patSetupGrid resetVisuals];
        [self refreshState];
    } else {
        if ([pat isEqualToString:_firstSecret]) {
            [_store setPatternString:_firstSecret];
            _enrollMode = 0;
            _firstSecret = nil;
            [_patSetupGrid resetVisuals];
            [self refreshState];
            _stageHintLbl.stringValue = @"9-dot pattern saved and enabled";
        } else {
            [_patSetupGrid flashError];
            _enrollMode = 3;
            _firstSecret = nil;
            _stageHintLbl.stringValue = @"Patterns did not match. Draw again.";
        }
    }
}

- (void)testLockAction:(id)sender {
    (void)sender;
    [self close];
    if (self.onTestLockRequested) self.onTestLockRequested();
}

- (void)close {
    if (!_win) return;
    _glass.state = NSVisualEffectStateInactive;
    [_win orderOut:nil];
    _win.delegate = nil;
    _pinSetupPad = nil;
    _patSetupGrid = nil;
    _container = nil;
    _glass = nil;
    _win = nil;
}

- (void)windowWillClose:(NSNotification *)notification {
    (void)notification;
    [self close];
}
@end
