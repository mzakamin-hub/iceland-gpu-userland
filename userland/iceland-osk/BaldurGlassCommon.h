// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurGlassCommon.h: Shared Liquid Glass drawing primitives, SF Symbol helpers,
// non-activating / keyable glass panels, and refresh-preserving HiDPI display helpers.
#pragma once

#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/QuartzCore.h>
#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include "BaldurOskCore.h"

// Assistive-tech high window level (1500) so OSK floats cleanly above SecurityAgent password sheets & Spotlight
static inline NSWindowLevel baldurOskBaseWindowLevel(void) {
    if (getuid() == 0) return (NSWindowLevel)(CGShieldingWindowLevel() + 1);
    return (NSWindowLevel)CGWindowLevelForKey(kCGAssistiveTechHighWindowLevelKey);
}

// Check whether the current Aqua session has macOS native ScreenLock active
static inline BOOL baldurIsSystemScreenLocked(void) {
    if (getuid() == 0) return YES;
    CFDictionaryRef d = CGSessionCopyCurrentDictionary();
    if (!d) return NO;
    BOOL locked = NO;
    CFTypeRef v = CFDictionaryGetValue(d, CFSTR("CGSSessionScreenIsLocked"));
    if (v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) locked = CFBooleanGetValue((CFBooleanRef)v) ? YES : NO;
        else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            int n = 0;
            CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n);
            locked = (n != 0);
        }
    }
    CFRelease(d);
    return locked;
}

// Zero-extra-link-flag check for macOS Secure Event Input (password dialogs / sudo / Keychain sheets)
static inline BOOL baldurIsSecureEventInputEnabled(void) {
    typedef Boolean (*BaldurIsSecureFn)(void);
    static BaldurIsSecureFn fn = NULL;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        fn = (BaldurIsSecureFn)dlsym(RTLD_DEFAULT, "IsSecureEventInputEnabled");
    });
    return (fn && fn()) ? YES : NO;
}

static inline void oskLog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static inline void oskLog(const char *fmt, ...) {
    char path[64];
    snprintf(path, sizeof(path), "/tmp/baldur-osk-%u.log", (unsigned)getuid());
    FILE *fp = fopen(path, "a");
    if (!fp) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(fp, fmt, ap);
    fprintf(fp, "\n");
    va_end(ap);
    fclose(fp);
}

// macOS 27 Control Center accent blue (#0A84FF)
static inline NSColor *baldurAccentBlue(void) {
    return [NSColor colorWithSRGBRed:0.04 green:0.52 blue:1.00 alpha:1.0];
}

// Native SF Symbol helper with crisp tinting
static inline NSImage *baldurSymbolImage(NSString *name, CGFloat ptSize, NSFontWeight weight, NSColor *tint) {
    if (!name.length) return nil;
    NSImage *img = [NSImage imageWithSystemSymbolName:name accessibilityDescription:nil];
    if (!img) return nil;
    NSImageSymbolConfiguration *cfg = [NSImageSymbolConfiguration configurationWithPointSize:ptSize weight:weight];
    img = [img imageWithSymbolConfiguration:cfg];
    if (!tint) return img;
    NSSize sz = img.size;
    if (sz.width < 1.0 || sz.height < 1.0) return img;
    NSImage *tinted = [[NSImage alloc] initWithSize:sz];
    [tinted lockFocus];
    [img drawAtPoint:NSZeroPoint fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
    [tint set];
    NSRectFillUsingOperation(NSMakeRect(0, 0, sz.width, sz.height), NSCompositingOperationSourceAtop);
    [tinted unlockFocus];
    return tinted;
}

// Draw a Liquid Glass rounded surface (dark translucent tint + top specular sheen + crisp white rim)
static inline void baldurDrawGlassCard(NSRect rect, CGFloat radius, CGFloat tintAlpha, CGFloat borderAlpha) {
    NSRect inset = NSInsetRect(rect, 0.5, 0.5);
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:inset
                                                         xRadius:radius yRadius:radius];
    // Layered dark frosted obsidian glass base
    [[NSColor colorWithSRGBRed:0.07 green:0.09 blue:0.13 alpha:tintAlpha] setFill];
    [path fill];

    // Specular top edge sheen (Liquid Glass refraction)
    [NSGraphicsContext saveGraphicsState];
    [path addClip];
    CGFloat sheenH = MIN(34.0, rect.size.height * 0.50);
    NSGradient *sheen = [[NSGradient alloc]
        initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:0.16]
                  endingColor:[NSColor colorWithWhite:1.0 alpha:0.0]];
    [sheen drawInRect:NSMakeRect(rect.origin.x, rect.origin.y, rect.size.width, sheenH)
                angle:90.0];
    // Subtle inner lower bounce highlight
    NSGradient *bounce = [[NSGradient alloc]
        initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:0.0]
                  endingColor:[NSColor colorWithWhite:1.0 alpha:0.05]];
    [bounce drawInRect:NSMakeRect(rect.origin.x, NSMaxY(rect) - 10.0, rect.size.width, 10.0)
                 angle:90.0];
    [NSGraphicsContext restoreGraphicsState];

    // Crisp outer hairline + subtle inner specular rim
    [[NSColor colorWithWhite:1.0 alpha:MAX(borderAlpha, 0.22)] setStroke];
    path.lineWidth = 0.90;
    [path stroke];
    if (rect.size.width > 12.0 && rect.size.height > 12.0) {
        NSBezierPath *inner = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(rect, 1.4, 1.4)
                                                              xRadius:MAX(0.0, radius - 0.9)
                                                              yRadius:MAX(0.0, radius - 0.9)];
        [[NSColor colorWithWhite:1.0 alpha:0.06] setStroke];
        inner.lineWidth = 0.6;
        [inner stroke];
    }
}

// Strictly Non-Activating Panel (NEVER steals key focus from password sheets / text fields!)
@interface BaldurNonActivatingPanel : NSPanel
@end
@implementation BaldurNonActivatingPanel {
    int _evtLogCount;
}
- (BOOL)canBecomeKeyWindow { return NO; }
- (BOOL)canBecomeMainWindow { return NO; }
- (void)sendEvent:(NSEvent *)event {
    NSEventType t = event.type;
    if (_evtLogCount < 20 &&
        (t == NSEventTypeDirectTouch || t == NSEventTypeLeftMouseDown || t == NSEventTypeLeftMouseUp)) {
        _evtLogCount++;
        oskLog("PanelEvt #%d type=%lu pt=(%.1f,%.1f)", _evtLogCount, (unsigned long)t,
               event.locationInWindow.x, event.locationInWindow.y);
    }
    [super sendEvent:event];
}
@end

// Keyable borderless panel (used for Control Center popover & Lock Screen so keyboard & clicks work)
@interface BaldurKeyableGlassPanel : NSPanel
@end
@implementation BaldurKeyableGlassPanel
- (BOOL)canBecomeKeyWindow { return YES; }
- (BOOL)canBecomeMainWindow { return NO; }
@end

// Create a Liquid Glass NSPanel with behind-window blur (set state = Inactive when ordered out!)
static inline NSPanel *baldurMakeGlassPanel(NSRect frame, CGFloat radius, BOOL keyable, NSVisualEffectView **glassOut) {
    Class cls = keyable ? [BaldurKeyableGlassPanel class] : [BaldurNonActivatingPanel class];
    NSWindowStyleMask mask = NSWindowStyleMaskBorderless | (keyable ? 0 : NSWindowStyleMaskNonactivatingPanel);
    NSPanel *p = [[cls alloc] initWithContentRect:frame
                                        styleMask:mask
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
    p.floatingPanel = YES;
    p.becomesKeyOnlyIfNeeded = !keyable;
    p.hidesOnDeactivate = NO;
    p.movableByWindowBackground = NO;
    p.opaque = NO;
    p.backgroundColor = [NSColor clearColor];
    p.hasShadow = YES;
    p.canBecomeVisibleWithoutLogin = YES;
    p.level = baldurOskBaseWindowLevel();
    p.appearance = [NSAppearance appearanceNamed:NSAppearanceNameVibrantDark];
    p.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces
                         | NSWindowCollectionBehaviorFullScreenAuxiliary;

    NSVisualEffectView *v = [[NSVisualEffectView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
    v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    v.material = NSVisualEffectMaterialHUDWindow;
    v.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    v.state = NSVisualEffectStateInactive; // Active ONLY while visible -> 0% idle CPU
    v.wantsLayer = YES;
    v.layer.cornerRadius = radius;
    v.layer.cornerCurve = kCACornerCurveContinuous;
    v.layer.masksToBounds = YES;
    p.contentView = v;
    if (glassOut) *glassOut = v;
    return p;
}

// -----------------------------------------------------------------------------
// Display Built-In Lookup, Refresh Rate & HiDPI Scale Helpers (1904x3040 panel)
// -----------------------------------------------------------------------------
static inline CGDirectDisplayID baldurBuiltinDisplay(void) {
    CGDirectDisplayID ids[8];
    uint32_t count = 0;
    if (CGGetActiveDisplayList(8, ids, &count) != kCGErrorSuccess || count == 0) {
        return CGMainDisplayID();
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (CGDisplayIsBuiltin(ids[i])) return ids[i];
    }
    return ids[0];
}

static inline int baldurCurrentDisplayRotationDeg(void) {
    CGDirectDisplayID d = baldurBuiltinDisplay();
    if (!d) return 0;
    return baldur_normalize_rotation_deg((int)llround(CGDisplayRotation(d)));
}

static inline double baldurCurrentRefreshRateHz(void) {
    CGDirectDisplayID d = baldurBuiltinDisplay();
    if (!d) return 165.0;
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(d);
    if (!cur) return 165.0;
    double hz = CGDisplayModeGetRefreshRate(cur);
    CGDisplayModeRelease(cur);
    return (hz >= 24.0 && hz <= 240.0) ? hz : 165.0;
}

static inline NSArray<NSNumber *> *baldurSupportedRefreshRates(void) {
    CGDirectDisplayID d = baldurBuiltinDisplay();
    if (!d) return @[ @(60), @(90), @(120), @(165) ];
    NSDictionary *opts = @{ (__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES };
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, (__bridge CFDictionaryRef)opts);
    if (!modes) return @[ @(60), @(90), @(120), @(165) ];
    NSMutableSet<NSNumber *> *set = [NSMutableSet set];
    CFIndex cnt = CFArrayGetCount(modes);
    for (CFIndex i = 0; i < cnt; ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        int hz = (int)llround(CGDisplayModeGetRefreshRate(m));
        if (hz >= 30 && hz <= 240) [set addObject:@(hz)];
    }
    CFRelease(modes);
    if (set.count == 0) return @[ @(165) ];
    return [[set allObjects] sortedArrayUsingSelector:@selector(compare:)];
}

static inline BOOL baldurApplyDisplayScaleAndRate(int pct, double preferredHz) {
    if (pct < 100 || pct > 250) return NO;
    CGDirectDisplayID d = baldurBuiltinDisplay();
    if (!d) return NO;
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(d);
    if (!cur) return NO;
    size_t cw = CGDisplayModeGetWidth(cur), ch = CGDisplayModeGetHeight(cur);
    double curHz = CGDisplayModeGetRefreshRate(cur);
    BOOL landscape = (cw > ch);
    CGDisplayModeRelease(cur);

    double targetHz = (preferredHz >= 24.0) ? preferredHz : curHz;
    NSDictionary *opts = @{ (__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES };
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, (__bridge CFDictionaryRef)opts);
    if (!modes) return NO;

    CFIndex cnt = CFArrayGetCount(modes);
    if (cnt <= 0) { CFRelease(modes); return NO; }
    BaldurDisplayModeDesc *descs = (BaldurDisplayModeDesc *)calloc((size_t)cnt, sizeof(BaldurDisplayModeDesc));
    if (!descs) { CFRelease(modes); return NO; }
    for (CFIndex i = 0; i < cnt; ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        descs[i].width = CGDisplayModeGetWidth(m);
        descs[i].height = CGDisplayModeGetHeight(m);
        descs[i].pixelWidth = CGDisplayModeGetPixelWidth(m);
        descs[i].refreshHz = CGDisplayModeGetRefreshRate(m);
    }
    int idx = baldur_select_display_mode(descs, (int)cnt, landscape ? true : false, pct, targetHz);
    free(descs);

    BOOL ok = NO;
    if (idx >= 0 && idx < cnt) {
        CGDisplayModeRef best = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, idx);
        size_t bw = CGDisplayModeGetWidth(best), bh = CGDisplayModeGetHeight(best);
        double bhz = CGDisplayModeGetRefreshRate(best);
        if (bw == cw && bh == ch && fabs(bhz - curHz) < 0.5) {
            ok = YES;
        } else {
            CGDisplayConfigRef cfg = NULL;
            if (CGBeginDisplayConfiguration(&cfg) == kCGErrorSuccess && cfg) {
                CGConfigureDisplayWithDisplayMode(cfg, d, best, NULL);
                ok = (CGCompleteDisplayConfiguration(cfg, kCGConfigurePermanently) == kCGErrorSuccess);
            }
        }
    }
    CFRelease(modes);
    return ok;
}

static inline BOOL baldurApplyDisplayScalePercent(int pct) {
    return baldurApplyDisplayScaleAndRate(pct, 0.0);
}

static inline BOOL baldurApplyRefreshRateHz(int targetHz, int fallbackScalePct) {
    if (targetHz < 30 || targetHz > 240) return NO;
    CGDirectDisplayID d = baldurBuiltinDisplay();
    if (!d) return NO;
    CGDisplayModeRef cur = CGDisplayCopyDisplayMode(d);
    if (!cur) return baldurApplyDisplayScaleAndRate(fallbackScalePct, (double)targetHz);
    size_t cw = CGDisplayModeGetWidth(cur), ch = CGDisplayModeGetHeight(cur);
    size_t cpw = CGDisplayModeGetPixelWidth(cur);
    double curHz = CGDisplayModeGetRefreshRate(cur);
    CGDisplayModeRelease(cur);
    if (fabs(curHz - (double)targetHz) < 0.5) return YES;

    NSDictionary *opts = @{ (__bridge NSString *)kCGDisplayShowDuplicateLowResolutionModes: @YES };
    CFArrayRef modes = CGDisplayCopyAllDisplayModes(d, (__bridge CFDictionaryRef)opts);
    if (!modes) return NO;
    CGDisplayModeRef best = NULL;
    double bestDiff = 1e9;
    CFIndex cnt = CFArrayGetCount(modes);
    for (CFIndex i = 0; i < cnt; ++i) {
        CGDisplayModeRef m = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, i);
        if (CGDisplayModeGetWidth(m) != cw || CGDisplayModeGetHeight(m) != ch) continue;
        if (CGDisplayModeGetPixelWidth(m) != cpw) continue;
        double diff = fabs(CGDisplayModeGetRefreshRate(m) - (double)targetHz);
        if (diff < bestDiff) {
            bestDiff = diff;
            best = m;
        }
    }
    BOOL ok = NO;
    if (best && bestDiff < 2.0) {
        CGDisplayConfigRef cfg = NULL;
        if (CGBeginDisplayConfiguration(&cfg) == kCGErrorSuccess && cfg) {
            CGConfigureDisplayWithDisplayMode(cfg, d, best, NULL);
            ok = (CGCompleteDisplayConfiguration(cfg, kCGConfigurePermanently) == kCGErrorSuccess);
        }
    }
    CFRelease(modes);
    if (!ok) ok = baldurApplyDisplayScaleAndRate(fallbackScalePct, (double)targetHz);
    return ok;
}
