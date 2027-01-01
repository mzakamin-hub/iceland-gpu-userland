// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurGlassCommon.h: Shared Liquid Glass drawing primitives (macOS 26/27 NSGlassEffectView
// with NSVisualEffectView fallback), SF Symbol helpers, non-activating / keyable glass panels,
// and refresh-preserving HiDPI display helpers.
#pragma once

#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/QuartzCore.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include "BaldurOskCore.h"

static NSString *const kBaldurGlassBackdropID = @"baldur.glass.backdrop";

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

// Convert AppKit bottom-left screen rect to Quartz top-left screen rect
static inline CGRect baldurQuartzRectFromAppKit(NSRect r) {
    NSRect primary = NSScreen.screens.count ? NSScreen.screens[0].frame : NSMakeRect(0, 0, 1696, 1200);
    return CGRectMake(r.origin.x, NSMaxY(primary) - NSMaxY(r), r.size.width, r.size.height);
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

// Check if native macOS 26/27 NSGlassEffectView is available at runtime
static inline Class baldurNativeGlassClass(void) {
    static Class cls = Nil;
    static dispatch_once_t onceToken;
    dispatch_once(&onceToken, ^{
        cls = NSClassFromString(@"NSGlassEffectView");
    });
    return cls;
}

static inline void baldurConfigureGlassEffectView(NSView *v, CGFloat radius, BaldurGlassStyle style) {
    if (!v) return;
    SEL setRadiusSel = NSSelectorFromString(@"setCornerRadius:");
    if ([v respondsToSelector:setRadiusSel]) {
        ((void (*)(id, SEL, CGFloat))objc_msgSend)(v, setRadiusSel, radius);
    }
    SEL setStyleSel = NSSelectorFromString(@"setStyle:");
    if ([v respondsToSelector:setStyleSel]) {
        NSInteger nsStyle = (style == kBaldurGlassClear) ? 1 : 0; // 0=Regular, 1=Clear
        ((void (*)(id, SEL, NSInteger))objc_msgSend)(v, setStyleSel, nsStyle);
    }
    SEL setTintSel = NSSelectorFromString(@"setTintColor:");
    if ([v respondsToSelector:setTintSel]) {
        NSColor *tint = (style == kBaldurGlassClear)
            ? [NSColor colorWithSRGBRed:0.92 green:0.96 blue:1.00 alpha:0.06]
            : [NSColor colorWithSRGBRed:0.86 green:0.91 blue:0.98 alpha:0.14];
        ((void (*)(id, SEL, NSColor *))objc_msgSend)(v, setTintSel, tint);
    }
    v.wantsLayer = YES;
    v.layer.cornerRadius = radius;
    v.layer.cornerCurve = kCACornerCurveContinuous;
    v.layer.masksToBounds = YES;
}

// Create a Liquid Glass backdrop view using native NSGlassEffectView (macOS 26/27) when
// available for Liquid/Clear styles, falling back gracefully to NSVisualEffectView.
static inline NSView *baldurMakeGlassBackdropView(NSRect frame, CGFloat radius, BaldurGlassStyle style) {
    BaldurGlassStyle st = baldur_osk_normalize_glass_style((int)style);
    Class glassCls = (st != kBaldurGlassDark) ? baldurNativeGlassClass() : Nil;
    if (glassCls != Nil) {
        NSView *gv = [[glassCls alloc] initWithFrame:frame];
        if (gv) {
            gv.identifier = kBaldurGlassBackdropID;
            gv.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
            baldurConfigureGlassEffectView(gv, radius, st);
            return gv;
        }
    }

    NSVisualEffectView *v = [[NSVisualEffectView alloc] initWithFrame:frame];
    v.identifier = kBaldurGlassBackdropID;
    v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    if (st == kBaldurGlassClear) {
        v.material = NSVisualEffectMaterialUnderWindowBackground;
    } else if (st == kBaldurGlassLiquid) {
        v.material = NSVisualEffectMaterialFullScreenUI;
    } else {
        v.material = NSVisualEffectMaterialHUDWindow;
    }
    v.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    v.state = NSVisualEffectStateInactive; // Active ONLY while visible -> 0% idle CPU
    v.wantsLayer = YES;
    v.layer.cornerRadius = radius;
    v.layer.cornerCurve = kCACornerCurveContinuous;
    v.layer.masksToBounds = YES;
    return v;
}

// Safely toggle active state on an NSVisualEffectView or container holding a backdrop view.
static inline void baldurSetGlassActive(NSView *view, BOOL active) {
    if (!view) return;
    if ([view isKindOfClass:[NSVisualEffectView class]]) {
        ((NSVisualEffectView *)view).state = active ? NSVisualEffectStateActive : NSVisualEffectStateInactive;
        return;
    }
    for (NSView *sub in view.subviews) {
        if ([sub.identifier isEqualToString:kBaldurGlassBackdropID]) {
            if ([sub isKindOfClass:[NSVisualEffectView class]]) {
                ((NSVisualEffectView *)sub).state = active ? NSVisualEffectStateActive : NSVisualEffectStateInactive;
            }
        }
    }
}

// Find the backdrop subview inside a container created by baldurMakeGlassPanelEx.
static inline NSView *baldurFindGlassBackdrop(NSView *container) {
    if (!container) return nil;
    for (NSView *sub in container.subviews) {
        if ([sub.identifier isEqualToString:kBaldurGlassBackdropID]) return sub;
    }
    return nil;
}

// Switch a live container's Liquid Glass style without disturbing foreground subviews.
static inline void baldurApplyGlassStyleToContainer(NSView *container, CGFloat radius, BaldurGlassStyle style, BOOL active) {
    if (!container) return;
    BaldurGlassStyle st = baldur_osk_normalize_glass_style((int)style);
    NSView *old = baldurFindGlassBackdrop(container);
    Class wantCls = (st != kBaldurGlassDark && baldurNativeGlassClass() != Nil)
        ? baldurNativeGlassClass()
        : [NSVisualEffectView class];

    if (old && [old isKindOfClass:wantCls]) {
        if ([old isKindOfClass:[NSVisualEffectView class]]) {
            NSVisualEffectView *ve = (NSVisualEffectView *)old;
            ve.material = (st == kBaldurGlassClear)
                ? NSVisualEffectMaterialUnderWindowBackground
                : ((st == kBaldurGlassLiquid) ? NSVisualEffectMaterialFullScreenUI : NSVisualEffectMaterialHUDWindow);
            ve.state = active ? NSVisualEffectStateActive : NSVisualEffectStateInactive;
            ve.layer.cornerRadius = radius;
            ve.layer.cornerCurve = kCACornerCurveContinuous;
        } else {
            baldurConfigureGlassEffectView(old, radius, st);
        }
        return;
    }

    NSView *replacement = baldurMakeGlassBackdropView(container.bounds, radius, st);
    baldurSetGlassActive(replacement, active);
    if (old) {
        [container addSubview:replacement positioned:NSWindowBelow relativeTo:old];
        [old removeFromSuperview];
    } else if (container.subviews.count > 0) {
        [container addSubview:replacement positioned:NSWindowBelow relativeTo:container.subviews.firstObject];
    } else {
        [container addSubview:replacement];
    }
}

// Enhanced Liquid Glass rounded card with multi-layer refractive sheen & specular rim.
static inline void baldurDrawGlassCardEx(NSRect rect, CGFloat radius, BaldurGlassStyle style, BOOL active) {
    BaldurGlassStyle st = baldur_osk_normalize_glass_style((int)style);
    NSRect inset = NSInsetRect(rect, 0.5, 0.5);
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:inset xRadius:radius yRadius:radius];

    NSColor *fill = nil;
    CGFloat sheenAlpha = 0.22;
    CGFloat rimAlpha = 0.34;
    CGFloat rimWidth = 0.85;

    if (st == kBaldurGlassClear) {
        fill = active
            ? [NSColor colorWithSRGBRed:0.14 green:0.24 blue:0.40 alpha:0.18]
            : [NSColor colorWithSRGBRed:0.16 green:0.20 blue:0.28 alpha:0.10];
        sheenAlpha = 0.36;
        rimAlpha = active ? 0.60 : 0.52;
        rimWidth = 1.0;
    } else if (st == kBaldurGlassLiquid) {
        // Modern airy frosted glass (visionOS / macOS Tahoe inspired)
        fill = active
            ? [NSColor colorWithSRGBRed:0.10 green:0.26 blue:0.48 alpha:0.34]
            : [NSColor colorWithSRGBRed:0.14 green:0.17 blue:0.23 alpha:0.22];
        sheenAlpha = 0.38;
        rimAlpha = active ? 0.62 : 0.50;
        rimWidth = 0.95;
    } else {
        fill = active
            ? [NSColor colorWithSRGBRed:0.08 green:0.18 blue:0.32 alpha:0.74]
            : [NSColor colorWithSRGBRed:0.08 green:0.10 blue:0.14 alpha:0.68];
        sheenAlpha = 0.18;
        rimAlpha = active ? 0.36 : 0.28;
        rimWidth = 0.85;
    }

    [fill setFill];
    [path fill];

    // Pearlescent frost veil + top specular meniscus + cool bottom bounce-light
    [NSGraphicsContext saveGraphicsState];
    [path addClip];
    if (st == kBaldurGlassLiquid) {
        NSGradient *frostVeil = [[NSGradient alloc]
            initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:0.22]
                      endingColor:[NSColor colorWithSRGBRed:0.84 green:0.91 blue:1.0 alpha:0.08]];
        [frostVeil drawInRect:inset angle:90.0];
    }
    NSGradient *topSheen = [[NSGradient alloc]
        initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:sheenAlpha]
                  endingColor:[NSColor colorWithWhite:1.0 alpha:0.0]];
    [topSheen drawInRect:NSMakeRect(inset.origin.x, inset.origin.y, inset.size.width, MIN(38.0, inset.size.height * 0.44))
                   angle:90.0];
    if (st != kBaldurGlassDark) {
        NSGradient *botGlow = [[NSGradient alloc]
            initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:0.0]
                      endingColor:[NSColor colorWithSRGBRed:0.76 green:0.88 blue:1.0 alpha:(st == kBaldurGlassClear ? 0.15 : 0.14)]];
        CGFloat bh = MIN(24.0, inset.size.height * 0.30);
        [botGlow drawInRect:NSMakeRect(inset.origin.x, NSMaxY(inset) - bh, inset.size.width, bh) angle:90.0];
    }
    [NSGraphicsContext restoreGraphicsState];

    // Soft inner luminous depth rim (thick frosted glass bevel)
    if (st != kBaldurGlassDark && inset.size.width > 6.0 && inset.size.height > 6.0) {
        NSBezierPath *innerRim = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(inset, 1.1, 1.1)
                                                                 xRadius:MAX(1.0, radius - 1.1)
                                                                 yRadius:MAX(1.0, radius - 1.1)];
        [[NSColor colorWithWhite:1.0 alpha:0.12] setStroke];
        innerRim.lineWidth = 0.6;
        [innerRim stroke];
    }

    // Crisp luminous outer rim
    [[NSColor colorWithWhite:1.0 alpha:rimAlpha] setStroke];
    path.lineWidth = rimWidth;
    [path stroke];
}

// Legacy wrapper (used by BaldurLockScreen.h and existing callers)
static inline void baldurDrawGlassCard(NSRect rect, CGFloat radius, CGFloat tintAlpha, CGFloat borderAlpha) {
    NSBezierPath *path = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(rect, 0.5, 0.5)
                                                         xRadius:radius yRadius:radius];
    [[NSColor colorWithSRGBRed:0.08 green:0.10 blue:0.14 alpha:tintAlpha] setFill];
    [path fill];

    [NSGraphicsContext saveGraphicsState];
    [path addClip];
    NSGradient *sheen = [[NSGradient alloc]
        initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:0.16]
                  endingColor:[NSColor colorWithWhite:1.0 alpha:0.0]];
    [sheen drawInRect:NSMakeRect(rect.origin.x, rect.origin.y, rect.size.width, MIN(28.0, rect.size.height * 0.48))
                angle:90.0];
    [NSGraphicsContext restoreGraphicsState];

    [[NSColor colorWithWhite:1.0 alpha:borderAlpha] setStroke];
    path.lineWidth = 0.85;
    [path stroke];
}

// Draw a modern frosted Liquid Glass keycap (keyStyle: 0=Std, 1=Func, 2=Accent, 3=TopBar, 4=Space, 5=TopAction)
static inline void baldurDrawLiquidKeycap(NSRect kr, CGFloat corner, BaldurGlassStyle style,
                                          int keyStyle, BOOL active, BOOL pressed) {
    BaldurGlassStyle st = baldur_osk_normalize_glass_style((int)style);
    NSColor *fill = nil;
    NSColor *stroke = nil;
    CGFloat sheenAlpha = (st == kBaldurGlassClear) ? 0.36 : ((st == kBaldurGlassLiquid) ? 0.30 : 0.18);

    if (keyStyle == 2) {
        fill = pressed
            ? [NSColor colorWithSRGBRed:0.30 green:0.70 blue:1.00 alpha:0.95]
            : [NSColor colorWithSRGBRed:0.10 green:0.56 blue:1.00 alpha:(st == kBaldurGlassClear ? 0.78 : 0.84)];
        stroke = [NSColor colorWithWhite:1.0 alpha:0.48];
    } else if (active) {
        fill = [NSColor colorWithSRGBRed:0.10 green:0.56 blue:1.00 alpha:(st == kBaldurGlassClear ? 0.70 : 0.84)];
        stroke = [NSColor colorWithWhite:1.0 alpha:0.52];
    } else if (keyStyle == 5) {
        // Frosted top-bar quick action chip (Undo/Cut/Copy/Paste/Select All)
        if (st == kBaldurGlassClear) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.48] : [NSColor colorWithSRGBRed:0.68 green:0.84 blue:1.0 alpha:0.16];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.36];
        } else if (st == kBaldurGlassLiquid) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.52] : [NSColor colorWithSRGBRed:0.68 green:0.84 blue:1.0 alpha:0.20];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.34];
        } else {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.38] : [NSColor colorWithSRGBRed:0.36 green:0.52 blue:0.74 alpha:0.28];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.22];
        }
    } else if (keyStyle == 3) {
        if (st == kBaldurGlassClear) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.42] : [NSColor colorWithWhite:1.0 alpha:0.14];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.30];
        } else if (st == kBaldurGlassLiquid) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.46] : [NSColor colorWithWhite:1.0 alpha:0.18];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.30];
        } else {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.34] : [NSColor colorWithWhite:1.0 alpha:0.12];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.16];
        }
    } else if (keyStyle == 1) {
        if (st == kBaldurGlassClear) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.44] : [NSColor colorWithSRGBRed:0.10 green:0.13 blue:0.19 alpha:0.20];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.30];
        } else if (st == kBaldurGlassLiquid) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.44] : [NSColor colorWithSRGBRed:0.10 green:0.13 blue:0.19 alpha:0.28];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.28];
        } else {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.34] : [NSColor colorWithWhite:0.08 alpha:0.32];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.16];
        }
    } else if (keyStyle == 4) {
        if (st == kBaldurGlassClear) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.48] : [NSColor colorWithWhite:1.0 alpha:0.22];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.38];
        } else if (st == kBaldurGlassLiquid) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.50] : [NSColor colorWithWhite:1.0 alpha:0.26];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.36];
        } else {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.36] : [NSColor colorWithWhite:1.0 alpha:0.18];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.20];
        }
    } else {
        if (st == kBaldurGlassClear) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.56] : [NSColor colorWithWhite:1.0 alpha:0.24];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.40];
        } else if (st == kBaldurGlassLiquid) {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.56] : [NSColor colorWithWhite:1.0 alpha:0.30];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.36];
        } else {
            fill = pressed ? [NSColor colorWithWhite:1.0 alpha:0.42] : [NSColor colorWithWhite:1.0 alpha:0.22];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.18];
        }
    }

    NSBezierPath *shadowP = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(kr.origin.x, kr.origin.y + 1.1, kr.size.width, kr.size.height)
                                                            xRadius:corner yRadius:corner];
    [[NSColor colorWithWhite:0.0 alpha:(st == kBaldurGlassDark ? 0.28 : 0.14)] setFill];
    [shadowP fill];

    NSBezierPath *kp = [NSBezierPath bezierPathWithRoundedRect:kr xRadius:corner yRadius:corner];
    [fill setFill];
    [kp fill];

    [NSGraphicsContext saveGraphicsState];
    [kp addClip];
    NSGradient *sheen = [[NSGradient alloc]
        initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:(pressed ? sheenAlpha + 0.16 : sheenAlpha)]
                  endingColor:[NSColor colorWithWhite:1.0 alpha:0.0]];
    [sheen drawInRect:NSMakeRect(kr.origin.x, kr.origin.y, kr.size.width, MIN(16.0, kr.size.height * 0.45))
                angle:90.0];
    [NSGraphicsContext restoreGraphicsState];

    [stroke setStroke];
    kp.lineWidth = pressed ? 1.0 : 0.65;
    [kp stroke];
}

// Subtle text shadow for crisp legibility over Clear/Liquid glass
static inline NSShadow *baldurGlassTextShadow(BaldurGlassStyle style) {
    if (style == kBaldurGlassDark) return nil;
    NSShadow *sh = [[NSShadow alloc] init];
    sh.shadowOffset = NSMakeSize(0.0, -0.7);
    sh.shadowBlurRadius = (style == kBaldurGlassClear) ? 2.4 : 2.0;
    sh.shadowColor = [NSColor colorWithWhite:0.0 alpha:(style == kBaldurGlassClear ? 0.68 : 0.48)];
    return sh;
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

// Modern Liquid Glass panel factory supporting NSGlassEffectView + NSVisualEffectView fallback
static inline NSPanel *baldurMakeGlassPanelEx(NSRect frame, CGFloat radius, BOOL keyable,
                                              BaldurGlassStyle style, NSView **containerOut) {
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

    NSView *root = [[NSView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
    root.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    root.wantsLayer = YES;
    root.layer.backgroundColor = [NSColor clearColor].CGColor;
    root.layer.cornerRadius = radius;
    root.layer.cornerCurve = kCACornerCurveContinuous;
    root.layer.masksToBounds = YES;

    NSView *backdrop = baldurMakeGlassBackdropView(root.bounds, radius, style);
    [root addSubview:backdrop];

    p.contentView = root;
    if (containerOut) *containerOut = root;
    return p;
}

// Legacy panel factory (kept for BaldurLockScreen.h compatibility)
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
    if (pct < 100 || pct > 300) return NO;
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
