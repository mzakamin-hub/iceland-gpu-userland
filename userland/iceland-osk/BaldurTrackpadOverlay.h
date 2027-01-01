// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurTrackpadOverlay.h: Liquid Glass Virtual Trackpad panel for baldur-osk.
// Supports Direct Touch (NSTouch), NT36536 digitizer mouse events, and MTP 2-finger scrollWheel
// with a decoupled virtual cursor so touchscreen taps never yank the pointer back onto the pad.
// Zero idle CPU when in Direct Touch mode (panel is destroyed on exit).
#pragma once

#import "BaldurGlassCommon.h"

@class BaldurTrackpadSurfaceView;

@interface BaldurTrackpadTouchGR : NSGestureRecognizer
@property (nonatomic, weak) BaldurTrackpadSurfaceView *padView;
- (instancetype)initWithPadView:(BaldurTrackpadSurfaceView *)pv;
@end

@interface BaldurTrackpadSurfaceView : NSView
@property (nonatomic, assign) double trackingGain;       // 0.40 .. 2.20
@property (nonatomic, assign) double scrollGain;         // 0.30 .. 2.00
@property (nonatomic, assign) BOOL naturalScroll;
@property (nonatomic, assign) BOOL tapToClick;
@property (nonatomic, assign) BOOL twoFingerRightClick;
@property (nonatomic, assign) BOOL tapDrag;
@property (nonatomic, assign) BaldurGlassStyle glassStyle;
@property (nonatomic, copy) void (^onCloseRequested)(void);
@property (nonatomic, copy) void (^onUserResized)(NSSize newSize);
- (void)handlePadTouches:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveTouches;
- (void)refreshAccessibilityStatus;
@end

@implementation BaldurTrackpadTouchGR
- (instancetype)initWithPadView:(BaldurTrackpadSurfaceView *)pv {
    self = [super initWithTarget:nil action:nil];
    if (self) {
        _padView = pv;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.delaysPrimaryMouseButtonEvents = NO;
    }
    return self;
}
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [self.padView handlePadTouches:event phase:NSTouchPhaseBegan];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
    else if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesMovedWithEvent:(NSEvent *)event {
    [self.padView handlePadTouches:event phase:NSTouchPhaseMoved];
    if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesEndedWithEvent:(NSEvent *)event {
    [self.padView handlePadTouches:event phase:NSTouchPhaseEnded];
    if (![self.padView hasActiveTouches]) self.state = NSGestureRecognizerStateEnded;
}
- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self.padView handlePadTouches:event phase:NSTouchPhaseCancelled];
    if (![self.padView hasActiveTouches]) self.state = NSGestureRecognizerStateCancelled;
}
@end

@implementation BaldurTrackpadSurfaceView {
    NSMutableDictionary<id, NSValue *> *_touchMap;
    NSRect _headerRect;
    NSRect _closeBtnRect;
    NSRect _axWarnRect;
    NSRect _padRect;
    NSRect _leftBtnRect;
    NSRect _dragBtnRect;
    NSRect _rightBtnRect;
    NSRect _resizeGripRect;

    BOOL _draggingWin;
    BOOL _resizingWin;
    NSPoint _winDragStartScreen;
    NSRect _winDragStartFrame;

    // Decoupled virtual cursor in Quartz display coordinates (top-left origin)
    CGPoint _virtualCursor;
    BOOL _hasVirtualCursor;
    BOOL _useSysctlPtr;
    BOOL _axTrusted;
    BOOL _dragLock;
    BOOL _suppressSelfEvents;
    uint8_t _btnMask;

    // Active finger visual indicator
    BOOL _fingerDown;
    NSPoint _fingerViewPt;
    int _activeButtonFlash; // 0=none, 1=left, 2=drag, 3=right

    // Touch gesture state
    int _maxTouchCount;
    BOOL _moved;
    BOOL _draggingLeftBtn;
    NSTimeInterval _gestureStartTime;
    NSTimeInterval _lastTapUpTime;
    NSPoint _gestureStartCentroid;
    NSPoint _lastCentroid;
    NSTimeInterval _lastDirectTouchTime;

    // Mouse-fallback gesture state (for NT36536 digitizer mouse events)
    BOOL _mousePadActive;
    BOOL _mouseMoved;
    BOOL _mouseDraggingLeft;
    NSTimeInterval _mouseStartTime;
    NSPoint _mouseStartPt;
    NSPoint _mouseLastPt;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _touchMap = [NSMutableDictionary dictionary];
        _trackingGain = 1.10;
        _scrollGain = 1.00;
        _naturalScroll = YES;
        _tapToClick = YES;
        _twoFingerRightClick = YES;
        _tapDrag = YES;
        _glassStyle = kBaldurGlassLiquid;
        uint64_t vprobe = 0;
        size_t vsz = sizeof(vprobe);
        if (sysctlbyname("kern.icehid_vptr", &vprobe, &vsz, NULL, 0) == 0) {
            _useSysctlPtr = YES;
            _axTrusted = YES;
            oskLog("VirtualTrackpad: using kern.icehid_vptr zero-TCC kernel HID mouse");
        } else {
            _useSysctlPtr = NO;
            _axTrusted = AXIsProcessTrusted() ? YES : NO;
        }
        self.wantsLayer = YES;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        [self addGestureRecognizer:[[BaldurTrackpadTouchGR alloc] initWithPadView:self]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (BOOL)acceptsFirstResponder { return NO; }
- (BOOL)mouseDownCanMoveWindow { return NO; }
- (BOOL)hasActiveTouches { return _touchMap.count > 0; }

- (void)refreshAccessibilityStatus {
    BOOL t = _useSysctlPtr ? YES : (AXIsProcessTrusted() ? YES : NO);
    if (t != _axTrusted) {
        _axTrusted = t;
        oskLog("VirtualTrackpad: AXIsProcessTrusted=%d (sysctlPtr=%d)", (int)t, (int)_useSysctlPtr);
        [self setNeedsDisplay:YES];
    }
}

- (void)sendSysctlPtrBtn:(uint8_t)btn dx:(int)dx dy:(int)dy wheel:(int)wh pan:(int)pan {
    int rdx = dx, rdy = dy, rwh = wh, rpan = pan;
    do {
        int sdx = rdx > 127 ? 127 : (rdx < -127 ? -127 : rdx);
        int sdy = rdy > 127 ? 127 : (rdy < -127 ? -127 : rdy);
        int swh = rwh > 127 ? 127 : (rwh < -127 ? -127 : rwh);
        int spn = rpan > 127 ? 127 : (rpan < -127 ? -127 : rpan);
        uint64_t pkt = ((uint64_t)(btn & 0x7u))
                     | ((uint64_t)((uint8_t)(int8_t)sdx) << 8)
                     | ((uint64_t)((uint8_t)(int8_t)sdy) << 16)
                     | ((uint64_t)((uint8_t)(int8_t)swh) << 24)
                     | ((uint64_t)((uint8_t)(int8_t)spn) << 32);
        (void)sysctlbyname("kern.icehid_vptr", NULL, NULL, &pkt, sizeof(pkt));
        rdx -= sdx; rdy -= sdy; rwh -= swh; rpan -= spn;
    } while (rdx != 0 || rdy != 0 || rwh != 0 || rpan != 0);
}

- (void)openAccessibilitySettings {
    oskLog("VirtualTrackpad: opening Privacy_Accessibility settings");
    NSURL *url = [NSURL URLWithString:@"x-apple.systempreferences:com.apple.preference.security?Privacy_Accessibility"];
    if (url) [[NSWorkspace sharedWorkspace] openURL:url];
}

- (void)layoutZones {
    NSRect b = self.bounds;
    _headerRect = NSMakeRect(0, 0, b.size.width, 34.0);
    _closeBtnRect = NSMakeRect(b.size.width - 30.0, 6.0, 22.0, 22.0);
    CGFloat padTop = _axTrusted ? 38.0 : 64.0;
    _axWarnRect = _axTrusted ? NSZeroRect : NSMakeRect(10.0, 34.0, b.size.width - 20.0, 24.0);

    CGFloat btnH = 36.0;
    CGFloat btnY = b.size.height - btnH - 10.0;
    _padRect = NSMakeRect(10.0, padTop, MAX(80.0, b.size.width - 20.0), MAX(60.0, btnY - padTop - 8.0));

    CGFloat gap = 6.0;
    CGFloat availW = b.size.width - 20.0 - gap * 2.0;
    CGFloat dragW = MAX(68.0, round(availW * 0.28));
    CGFloat clickW = floor((availW - dragW) * 0.5);
    _leftBtnRect  = NSMakeRect(10.0, btnY, clickW, btnH);
    _dragBtnRect  = NSMakeRect(10.0 + clickW + gap, btnY, dragW, btnH);
    _rightBtnRect = NSMakeRect(10.0 + clickW + gap + dragW + gap, btnY, availW - clickW - dragW, btnH);
    _resizeGripRect = NSMakeRect(b.size.width - 20.0, b.size.height - 20.0, 20.0, 20.0);
}

- (void)ensureVirtualCursorInitialized {
    CGDirectDisplayID d = baldurBuiltinDisplay();
    CGRect bounds = CGDisplayBounds(d);
    if (CGRectIsEmpty(bounds)) bounds = CGRectMake(0, 0, 1696, 1200);
    CGRect panelQ = self.window ? baldurQuartzRectFromAppKit(self.window.frame) : CGRectZero;

    if (!_hasVirtualCursor) {
        CGEventRef ev = CGEventCreate(NULL);
        CGPoint cur = ev ? CGEventGetLocation(ev) : CGPointZero;
        if (ev) CFRelease(ev);
        if (!CGRectIsEmpty(panelQ) && CGRectContainsPoint(panelQ, cur)) {
            _virtualCursor = CGPointMake(round(CGRectGetMidX(bounds)), round(CGRectGetMidY(bounds) * 0.65));
        } else {
            _virtualCursor = CGPointMake(MAX(bounds.origin.x, MIN(CGRectGetMaxX(bounds) - 1.0, cur.x)),
                                         MAX(bounds.origin.y, MIN(CGRectGetMaxY(bounds) - 1.0, cur.y)));
        }
        _hasVirtualCursor = YES;
        oskLog("VirtualTrackpad: init cursor (%.0f,%.0f) bounds=%.0fx%.0f ax=%d",
               _virtualCursor.x, _virtualCursor.y, bounds.size.width, bounds.size.height, (int)_axTrusted);
    }
}

- (void)postEventWithSelfPassthrough:(void (^)(BOOL overPanel))block {
    if (!block) return;
    CGRect panelQ = self.window ? baldurQuartzRectFromAppKit(self.window.frame) : CGRectZero;
    BOOL overPanel = (!CGRectIsEmpty(panelQ) && CGRectContainsPoint(panelQ, _virtualCursor));
    if (overPanel && self.window) {
        _suppressSelfEvents = YES;
        self.window.ignoresMouseEvents = YES;
    }
    block(overPanel);
    if (overPanel && self.window) {
        self.window.ignoresMouseEvents = NO;
        _suppressSelfEvents = NO;
    }
}

- (void)moveCursorByDX:(CGFloat)dx dy:(CGFloat)dy dragging:(BOOL)dragging {
    [self ensureVirtualCursorInitialized];
    CGDirectDisplayID d = baldurBuiltinDisplay();
    CGRect bounds = CGDisplayBounds(d);
    if (CGRectIsEmpty(bounds)) bounds = CGRectMake(0, 0, 1696, 1200);

    double nx = _virtualCursor.x, ny = _virtualCursor.y;
    baldur_trackpad_apply_delta(_virtualCursor.x, _virtualCursor.y,
                                dx, dy, _trackingGain * 1.45,
                                bounds.origin.x, bounds.origin.y,
                                CGRectGetMaxX(bounds) - 1.0, CGRectGetMaxY(bounds) - 1.0,
                                &nx, &ny);
    _virtualCursor = CGPointMake(nx, ny);
    BOOL holdLeft = dragging || _dragLock;
    if (_useSysctlPtr) {
        uint8_t mask = holdLeft ? 1u : 0u;
        _btnMask = mask;
        int idx = (int)llround(dx * _trackingGain * 1.45);
        int idy = (int)llround(dy * _trackingGain * 1.45);
        if (idx != 0 || idy != 0) {
            [self sendSysctlPtrBtn:mask dx:idx dy:idy wheel:0 pan:0];
        }
        [self setNeedsDisplay:YES];
        return;
    }

    CGWarpMouseCursorPosition(_virtualCursor);
    CGEventType type = holdLeft ? kCGEventLeftMouseDragged : kCGEventMouseMoved;
    CGEventRef ev = CGEventCreateMouseEvent(NULL, type, _virtualCursor, kCGMouseButtonLeft);
    if (ev) {
        CGEventSetIntegerValueField(ev, kCGMouseEventDeltaX, (int64_t)llround(dx));
        CGEventSetIntegerValueField(ev, kCGMouseEventDeltaY, (int64_t)llround(dy));
        [self postEventWithSelfPassthrough:^(BOOL overPanel) {
            (void)overPanel;
            CGEventPost(kCGHIDEventTap, ev);
        }];
        CFRelease(ev);
    }
    [self setNeedsDisplay:YES];
}

- (void)postClickRight:(BOOL)right {
    [self ensureVirtualCursorInitialized];
    [self refreshAccessibilityStatus];
    if (_useSysctlPtr) {
        uint8_t bit = right ? 2u : 1u;
        [self sendSysctlPtrBtn:(_btnMask | bit) dx:0 dy:0 wheel:0 pan:0];
        [self sendSysctlPtrBtn:(_btnMask & (uint8_t)~bit) dx:0 dy:0 wheel:0 pan:0];
    } else {
        CGPoint pt = _virtualCursor;
        CGWarpMouseCursorPosition(pt);
        CGEventType downT = right ? kCGEventRightMouseDown : kCGEventLeftMouseDown;
        CGEventType upT   = right ? kCGEventRightMouseUp   : kCGEventLeftMouseUp;
        CGMouseButton btn = right ? kCGMouseButtonRight    : kCGMouseButtonLeft;
        CGEventRef dEv = CGEventCreateMouseEvent(NULL, downT, pt, btn);
        CGEventRef uEv = CGEventCreateMouseEvent(NULL, upT, pt, btn);
        [self postEventWithSelfPassthrough:^(BOOL overPanel) {
            (void)overPanel;
            if (dEv) CGEventPost(kCGHIDEventTap, dEv);
            if (uEv) CGEventPost(kCGHIDEventTap, uEv);
        }];
        if (dEv) CFRelease(dEv);
        if (uEv) CFRelease(uEv);
    }

    _activeButtonFlash = right ? 3 : 1;
    [self setNeedsDisplay:YES];
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(120 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurTrackpadSurfaceView *s = weakSelf;
        if (!s) return;
        s->_activeButtonFlash = 0;
        [s setNeedsDisplay:YES];
    });
}

- (void)postLeftDragEdge:(BOOL)down {
    [self ensureVirtualCursorInitialized];
    if (_useSysctlPtr) {
        _btnMask = down ? (_btnMask | 1u) : (_btnMask & (uint8_t)~1u);
        [self sendSysctlPtrBtn:_btnMask dx:0 dy:0 wheel:0 pan:0];
        return;
    }
    CGPoint pt = _virtualCursor;
    CGWarpMouseCursorPosition(pt);
    CGEventRef ev = CGEventCreateMouseEvent(NULL, down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp, pt, kCGMouseButtonLeft);
    if (ev) {
        [self postEventWithSelfPassthrough:^(BOOL overPanel) {
            (void)overPanel;
            CGEventPost(kCGHIDEventTap, ev);
        }];
        CFRelease(ev);
    }
}

- (void)toggleDragLock {
    _dragLock = !_dragLock;
    [self postLeftDragEdge:_dragLock];
    [self setNeedsDisplay:YES];
}

- (void)postScrollDX:(CGFloat)dx dy:(CGFloat)dy {
    [self ensureVirtualCursorInitialized];
    CGFloat sign = _naturalScroll ? 1.0 : -1.0;
    int32_t sx = (int32_t)llround(dx * sign * _scrollGain * 1.6);
    int32_t sy = (int32_t)llround(dy * sign * _scrollGain * 1.6);
    if (sx == 0 && sy == 0) return;
    if (_useSysctlPtr) {
        int wh = (int)llround((double)sy / 6.0);
        int pn = (int)llround((double)sx / 6.0);
        if (wh == 0 && sy != 0) wh = sy > 0 ? 1 : -1;
        if (pn == 0 && sx != 0) pn = sx > 0 ? 1 : -1;
        [self sendSysctlPtrBtn:_btnMask dx:0 dy:0 wheel:wh pan:pn];
        return;
    }
    CGWarpMouseCursorPosition(_virtualCursor);
    CGEventRef ev = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, sy, sx);
    if (ev) {
        [self postEventWithSelfPassthrough:^(BOOL overPanel) {
            (void)overPanel;
            CGEventPost(kCGHIDEventTap, ev);
        }];
        CFRelease(ev);
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self layoutZones];
    NSRect b = self.bounds;
    BaldurGlassStyle st = baldur_osk_normalize_glass_style((int)_glassStyle);
    NSShadow *tsh = baldurGlassTextShadow(st);

    baldurDrawGlassCardEx(b, 22.0, st, NO);

    // Header pill & title + live virtual cursor readout
    NSBezierPath *grab = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(b.size.width * 0.5 - 24.0, 7.0, 48.0, 3.5)
                                                         xRadius:1.75 yRadius:1.75];
    [[NSColor colorWithWhite:1.0 alpha:0.42] setFill];
    [grab fill];

    NSMutableDictionary *ta = [@{
        NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.92],
    } mutableCopy];
    if (tsh) ta[NSShadowAttributeName] = tsh;

    NSString *hdrTitle = _hasVirtualCursor
        ? [NSString stringWithFormat:@"Trackpad · %.0f, %.0f", _virtualCursor.x, _virtualCursor.y]
        : @"Virtual Trackpad";
    [hdrTitle drawAtPoint:NSMakePoint(14.0, 15.0) withAttributes:ta];

    // Close button
    NSBezierPath *cb = [NSBezierPath bezierPathWithOvalInRect:_closeBtnRect];
    [[NSColor colorWithWhite:1.0 alpha:0.20] setFill];
    [cb fill];
    NSImage *xImg = baldurSymbolImage(@"xmark", 10.0, NSFontWeightBold, [NSColor whiteColor]);
    if (xImg) {
        [xImg drawInRect:NSMakeRect(NSMidX(_closeBtnRect) - xImg.size.width * 0.5,
                                    NSMidY(_closeBtnRect) - xImg.size.height * 0.5,
                                    xImg.size.width, xImg.size.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Accessibility TCC warning banner (clickable)
    if (!_axTrusted && !NSIsEmptyRect(_axWarnRect)) {
        NSBezierPath *wp = [NSBezierPath bezierPathWithRoundedRect:_axWarnRect xRadius:8.0 yRadius:8.0];
        [[NSColor colorWithSRGBRed:0.95 green:0.58 blue:0.12 alpha:0.32] setFill];
        [wp fill];
        [[NSColor colorWithSRGBRed:1.0 green:0.74 blue:0.28 alpha:0.65] setStroke];
        wp.lineWidth = 0.8;
        [wp stroke];
        NSDictionary *wa = @{
            NSFontAttributeName: [NSFont systemFontOfSize:10.0 weight:NSFontWeightSemibold],
            NSForegroundColorAttributeName: [NSColor colorWithSRGBRed:1.0 green:0.90 blue:0.66 alpha:0.98],
        };
        NSString *msg = @"Accessibility needed for clicks — tap to open Settings";
        NSSize msz = [msg sizeWithAttributes:wa];
        [msg drawAtPoint:NSMakePoint(NSMidX(_axWarnRect) - msz.width * 0.5,
                                     NSMidY(_axWarnRect) - msz.height * 0.5)
          withAttributes:wa];
    }

    // Center Liquid Glass touch surface
    NSBezierPath *pp = [NSBezierPath bezierPathWithRoundedRect:_padRect xRadius:16.0 yRadius:16.0];
    [[NSColor colorWithWhite:1.0 alpha:(st == kBaldurGlassClear ? 0.08 : 0.09)] setFill];
    [pp fill];
    [[NSColor colorWithWhite:1.0 alpha:(st == kBaldurGlassClear ? 0.30 : 0.20)] setStroke];
    pp.lineWidth = 0.8;
    [pp stroke];

    // Subtle dot grid inside pad surface
    [[NSColor colorWithWhite:1.0 alpha:0.08] setFill];
    for (CGFloat gx = _padRect.origin.x + 24.0; gx < NSMaxX(_padRect) - 16.0; gx += 30.0) {
        for (CGFloat gy = _padRect.origin.y + 20.0; gy < NSMaxY(_padRect) - 16.0; gy += 30.0) {
            NSRectFill(NSMakeRect(gx, gy, 1.5, 1.5));
        }
    }

    // Watermark pointer hint
    NSImage *wm = baldurSymbolImage(@"hand.point.up.left.fill", 24.0, NSFontWeightLight,
                                    [NSColor colorWithWhite:1.0 alpha:0.18]);
    if (wm) {
        [wm drawInRect:NSMakeRect(NSMidX(_padRect) - wm.size.width * 0.5,
                                  NSMidY(_padRect) - wm.size.height * 0.5 - 6.0,
                                  wm.size.width, wm.size.height)
              fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }
    NSDictionary *ha = @{
        NSFontAttributeName: [NSFont systemFontOfSize:9.5 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.36],
    };
    NSString *hint = _dragLock ? @"Drag Lock Active · Slide to Drag" : @"Drag to Move · Tap to Click · 2-Finger Scroll";
    NSSize hsz = [hint sizeWithAttributes:ha];
    [hint drawAtPoint:NSMakePoint(NSMidX(_padRect) - hsz.width * 0.5, NSMaxY(_padRect) - hsz.height - 8.0)
       withAttributes:ha];

    // Live finger touch ripple indicator
    if (_fingerDown && NSPointInRect(_fingerViewPt, _padRect)) {
        NSRect outer = NSMakeRect(_fingerViewPt.x - 16.0, _fingerViewPt.y - 16.0, 32.0, 32.0);
        NSBezierPath *op = [NSBezierPath bezierPathWithOvalInRect:outer];
        [[baldurAccentBlue() colorWithAlphaComponent:0.26] setFill];
        [op fill];
        [[NSColor colorWithWhite:1.0 alpha:0.62] setStroke];
        op.lineWidth = 1.0;
        [op stroke];
    }

    // Bottom Liquid Glass click buttons (Left | Drag Lock | Right)
    NSRect btnRects[3] = { _leftBtnRect, _dragBtnRect, _rightBtnRect };
    NSString *btnLabels[3] = { @"Left Click", (_dragLock ? @"Dragging" : @"Drag Lock"), @"Right Click" };
    BOOL btnActive[3] = { (_activeButtonFlash == 1), _dragLock, (_activeButtonFlash == 3) };
    for (int i = 0; i < 3; ++i) {
        baldurDrawLiquidKeycap(btnRects[i], 11.0, st, (i == 1 && _dragLock) ? 2 : 4, btnActive[i], btnActive[i]);
        NSMutableDictionary *ba = [@{
            NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
            NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.95],
        } mutableCopy];
        if (tsh) ba[NSShadowAttributeName] = tsh;
        NSSize tsz = [btnLabels[i] sizeWithAttributes:ba];
        [btnLabels[i] drawAtPoint:NSMakePoint(NSMidX(btnRects[i]) - tsz.width * 0.5,
                                              NSMidY(btnRects[i]) - tsz.height * 0.5)
                   withAttributes:ba];
    }

    // Bottom-right resize grip ticks
    [[NSColor colorWithWhite:1.0 alpha:0.35] setStroke];
    for (int i = 0; i < 2; ++i) {
        CGFloat off = 4.0 + i * 4.5;
        [NSBezierPath strokeLineFromPoint:NSMakePoint(b.size.width - off, b.size.height - 3.0)
                                  toPoint:NSMakePoint(b.size.width - 3.0, b.size.height - off)];
    }
}

- (NSPoint)centroidOfActiveTouches {
    if (_touchMap.count == 0) return NSZeroPoint;
    CGFloat sx = 0, sy = 0;
    for (NSValue *v in _touchMap.allValues) {
        NSPoint p = v.pointValue;
        sx += p.x;
        sy += p.y;
    }
    return NSMakePoint(sx / (CGFloat)_touchMap.count, sy / (CGFloat)_touchMap.count);
}

- (void)handlePadTouches:(NSEvent *)event phase:(NSTouchPhase)phase {
    if (_suppressSelfEvents) return;
    [self layoutZones];
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSSet<NSTouch *> *touches = [event touchesMatchingPhase:phase inView:self];
    if (touches.count == 0) return;

    if (phase == NSTouchPhaseBegan) {
        BOOL wasEmpty = (_touchMap.count == 0);
        for (NSTouch *t in touches) {
            NSPoint p = [t locationInView:self];
            if (wasEmpty && _touchMap.count == 0) {
                if (NSPointInRect(p, _closeBtnRect)) {
                    if (self.onCloseRequested) self.onCloseRequested();
                    return;
                }
                if (!_axTrusted && NSPointInRect(p, _axWarnRect)) {
                    [self openAccessibilitySettings];
                    return;
                }
                if (NSPointInRect(p, _resizeGripRect)) {
                    _resizingWin = YES;
                    _winDragStartScreen = [self.window convertPointToScreen:[self convertPoint:p toView:nil]];
                    _winDragStartFrame = self.window.frame;
                    _touchMap[t.identity] = [NSValue valueWithPoint:p];
                    return;
                }
                if (NSPointInRect(p, _headerRect)) {
                    _draggingWin = YES;
                    _winDragStartScreen = [self.window convertPointToScreen:[self convertPoint:p toView:nil]];
                    _winDragStartFrame = self.window.frame;
                    _touchMap[t.identity] = [NSValue valueWithPoint:p];
                    return;
                }
                if (NSPointInRect(p, _leftBtnRect)) { [self postClickRight:NO]; return; }
                if (NSPointInRect(p, _dragBtnRect)) { [self toggleDragLock]; return; }
                if (NSPointInRect(p, _rightBtnRect)) { [self postClickRight:YES]; return; }
            }
            _touchMap[t.identity] = [NSValue valueWithPoint:p];
        }
        int cnt = (int)_touchMap.count;
        if (wasEmpty) {
            _maxTouchCount = cnt;
            _moved = NO;
            _gestureStartTime = _lastDirectTouchTime;
            _gestureStartCentroid = [self centroidOfActiveTouches];
            _lastCentroid = _gestureStartCentroid;
            _fingerDown = YES;
            _fingerViewPt = _gestureStartCentroid;
            [self ensureVirtualCursorInitialized];
            if (_tapDrag && cnt == 1 && !_dragLock && (_lastDirectTouchTime - _lastTapUpTime) < 0.28) {
                _draggingLeftBtn = YES;
                [self postLeftDragEdge:YES];
            }
            [self setNeedsDisplay:YES];
        } else {
            if (cnt > _maxTouchCount) _maxTouchCount = cnt;
            _lastCentroid = [self centroidOfActiveTouches];
            _fingerViewPt = _lastCentroid;
        }
    } else if (phase == NSTouchPhaseMoved) {
        for (NSTouch *t in touches) {
            if (_touchMap[t.identity]) {
                _touchMap[t.identity] = [NSValue valueWithPoint:[t locationInView:self]];
            }
        }
        if (_resizingWin || _draggingWin) {
            NSTouch *t = [touches anyObject];
            if (t) {
                NSPoint p = [t locationInView:self];
                NSPoint scr = [self.window convertPointToScreen:[self convertPoint:p toView:nil]];
                CGFloat dx = scr.x - _winDragStartScreen.x;
                CGFloat dy = scr.y - _winDragStartScreen.y;
                if (_resizingWin) {
                    CGFloat newW = round(MAX(260.0, MIN(640.0, _winDragStartFrame.size.width + dx)));
                    CGFloat newH = round(MAX(190.0, MIN(480.0, _winDragStartFrame.size.height - dy)));
                    CGFloat newY = NSMaxY(_winDragStartFrame) - newH;
                    [self.window setFrame:NSMakeRect(_winDragStartFrame.origin.x, newY, newW, newH) display:YES];
                    if (self.onUserResized) self.onUserResized(NSMakeSize(newW, newH));
                } else {
                    [self.window setFrameOrigin:NSMakePoint(_winDragStartFrame.origin.x + dx,
                                                            _winDragStartFrame.origin.y + dy)];
                }
            }
            return;
        }
        NSPoint c = [self centroidOfActiveTouches];
        CGFloat dx = c.x - _lastCentroid.x;
        CGFloat dy = c.y - _lastCentroid.y;
        _lastCentroid = c;
        _fingerViewPt = c;
        if (hypot(c.x - _gestureStartCentroid.x, c.y - _gestureStartCentroid.y) > 4.5) _moved = YES;
        if (_touchMap.count == 1) {
            [self moveCursorByDX:dx dy:dy dragging:_draggingLeftBtn];
        } else if (_touchMap.count >= 2) {
            [self postScrollDX:dx * 1.8 dy:dy * 1.8];
        }
    } else if (phase == NSTouchPhaseEnded || phase == NSTouchPhaseCancelled) {
        for (NSTouch *t in touches) [_touchMap removeObjectForKey:t.identity];
        if (_touchMap.count == 0) {
            _fingerDown = NO;
            if (_resizingWin) { _resizingWin = NO; return; }
            if (_draggingWin) { _draggingWin = NO; return; }
            if (_draggingLeftBtn) {
                [self postLeftDragEdge:NO];
                _draggingLeftBtn = NO;
                [self setNeedsDisplay:YES];
                return;
            }
            NSTimeInterval dur = _lastDirectTouchTime - _gestureStartTime;
            if (phase == NSTouchPhaseEnded && !_moved && dur < 0.30) {
                if (_maxTouchCount >= 2 && _twoFingerRightClick) {
                    [self postClickRight:YES];
                } else if (_maxTouchCount == 1 && _tapToClick) {
                    [self postClickRight:NO];
                    _lastTapUpTime = _lastDirectTouchTime;
                }
            }
            _maxTouchCount = 0;
            [self setNeedsDisplay:YES];
        } else {
            _lastCentroid = [self centroidOfActiveTouches];
            _fingerViewPt = _lastCentroid;
        }
    }
}

// Full mouse/digitizer tracking fallback (handles NT36536 touch events routed as leftMouse*)
- (void)mouseDown:(NSEvent *)event {
    if (_suppressSelfEvents) return;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self layoutZones];
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (NSPointInRect(p, _closeBtnRect)) {
        if (self.onCloseRequested) self.onCloseRequested();
        return;
    }
    if (!_axTrusted && NSPointInRect(p, _axWarnRect)) {
        [self openAccessibilitySettings];
        return;
    }
    if (NSPointInRect(p, _resizeGripRect)) {
        _resizingWin = YES;
        _winDragStartScreen = [NSEvent mouseLocation];
        _winDragStartFrame = self.window.frame;
        return;
    }
    if (NSPointInRect(p, _headerRect)) {
        _draggingWin = YES;
        _winDragStartScreen = [NSEvent mouseLocation];
        _winDragStartFrame = self.window.frame;
        return;
    }
    if (NSPointInRect(p, _leftBtnRect)) { [self postClickRight:NO]; return; }
    if (NSPointInRect(p, _dragBtnRect)) { [self toggleDragLock]; return; }
    if (NSPointInRect(p, _rightBtnRect)) { [self postClickRight:YES]; return; }

    _mousePadActive = YES;
    _mouseMoved = NO;
    _mouseStartTime = [NSDate timeIntervalSinceReferenceDate];
    _mouseStartPt = p;
    _mouseLastPt = p;
    _fingerDown = YES;
    _fingerViewPt = p;
    [self ensureVirtualCursorInitialized];
    if (_tapDrag && !_dragLock && (_mouseStartTime - _lastTapUpTime) < 0.28) {
        _mouseDraggingLeft = YES;
        [self postLeftDragEdge:YES];
    }
    [self setNeedsDisplay:YES];
}

- (void)mouseDragged:(NSEvent *)event {
    if (_suppressSelfEvents) return;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    if (_resizingWin) {
        NSPoint scr = [NSEvent mouseLocation];
        CGFloat newW = round(MAX(260.0, MIN(640.0, _winDragStartFrame.size.width + (scr.x - _winDragStartScreen.x))));
        CGFloat newH = round(MAX(190.0, MIN(480.0, _winDragStartFrame.size.height - (scr.y - _winDragStartScreen.y))));
        CGFloat newY = NSMaxY(_winDragStartFrame) - newH;
        [self.window setFrame:NSMakeRect(_winDragStartFrame.origin.x, newY, newW, newH) display:YES];
        if (self.onUserResized) self.onUserResized(NSMakeSize(newW, newH));
        return;
    }
    if (_draggingWin) {
        NSPoint scr = [NSEvent mouseLocation];
        [self.window setFrameOrigin:NSMakePoint(_winDragStartFrame.origin.x + (scr.x - _winDragStartScreen.x),
                                                _winDragStartFrame.origin.y + (scr.y - _winDragStartScreen.y))];
        return;
    }
    if (_mousePadActive) {
        NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
        CGFloat dx = p.x - _mouseLastPt.x;
        CGFloat dy = p.y - _mouseLastPt.y;
        _mouseLastPt = p;
        _fingerViewPt = p;
        if (hypot(p.x - _mouseStartPt.x, p.y - _mouseStartPt.y) > 4.5) _mouseMoved = YES;
        [self moveCursorByDX:dx dy:dy dragging:_mouseDraggingLeft];
    }
}

- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (_suppressSelfEvents) return;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    if (_resizingWin) { _resizingWin = NO; return; }
    if (_draggingWin) { _draggingWin = NO; return; }
    if (_mousePadActive) {
        _mousePadActive = NO;
        _fingerDown = NO;
        if (_mouseDraggingLeft) {
            [self postLeftDragEdge:NO];
            _mouseDraggingLeft = NO;
        } else {
            NSTimeInterval dur = [NSDate timeIntervalSinceReferenceDate] - _mouseStartTime;
            if (!_mouseMoved && dur < 0.30 && _tapToClick) {
                [self postClickRight:NO];
                _lastTapUpTime = [NSDate timeIntervalSinceReferenceDate];
            }
        }
        [self setNeedsDisplay:YES];
    }
}

// Forward 2-finger MTP scrollWheel events to the decoupled virtual cursor
- (void)scrollWheel:(NSEvent *)event {
    if (_suppressSelfEvents) return;
    CGFloat dx = event.hasPreciseScrollingDeltas ? event.scrollingDeltaX : event.scrollingDeltaX * 12.0;
    CGFloat dy = event.hasPreciseScrollingDeltas ? event.scrollingDeltaY : event.scrollingDeltaY * 12.0;
    [self postScrollDX:dx dy:dy];
}

- (void)rightMouseDown:(NSEvent *)event {
    (void)event;
    if (_suppressSelfEvents) return;
    if (_twoFingerRightClick) [self postClickRight:YES];
}
@end

@interface BaldurTrackpadOverlayController : NSObject
@property (nonatomic, readonly) BOOL visible;
@property (nonatomic, assign) double trackingGain;
@property (nonatomic, assign) double scrollGain;
@property (nonatomic, assign) BOOL naturalScroll;
@property (nonatomic, assign) BOOL tapToClick;
@property (nonatomic, assign) BOOL twoFingerRightClick;
@property (nonatomic, assign) BOOL tapDrag;
@property (nonatomic, assign) BaldurGlassStyle glassStyle;
@property (nonatomic, copy) void (^onClosed)(void);
- (void)show;
- (void)hide;
- (void)syncSettings;
- (void)reposition;
@end

@implementation BaldurTrackpadOverlayController {
    NSPanel *_panel;
    NSView *_glass;
    BaldurTrackpadSurfaceView *_padView;
    NSSize _userSize;
}

- (instancetype)init {
    self = [super init];
    if (self) {
        _trackingGain = 1.10;
        _scrollGain = 1.00;
        _naturalScroll = YES;
        _tapToClick = YES;
        _twoFingerRightClick = YES;
        _tapDrag = YES;
        _glassStyle = kBaldurGlassLiquid;
        _userSize = NSMakeSize(380.0, 270.0);
    }
    return self;
}

- (BOOL)visible { return _panel != nil && _panel.isVisible; }

- (void)syncSettings {
    if (!_padView) return;
    _padView.trackingGain = _trackingGain;
    _padView.scrollGain = _scrollGain;
    _padView.naturalScroll = _naturalScroll;
    _padView.tapToClick = _tapToClick;
    _padView.twoFingerRightClick = _twoFingerRightClick;
    _padView.tapDrag = _tapDrag;
    _padView.glassStyle = _glassStyle;
    baldurApplyGlassStyleToContainer(_glass, 22.0, _glassStyle, self.visible);
    [_padView refreshAccessibilityStatus];
    [_padView setNeedsDisplay:YES];
}

- (void)reposition {
    if (!_panel) return;
    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
    CGFloat w = MAX(260.0, MIN(vf.size.width - 28.0, _userSize.width));
    CGFloat h = MAX(190.0, MIN(vf.size.height * 0.42, _userSize.height));
    CGFloat x = round(NSMaxX(vf) - w - 18.0);
    CGFloat y = round(vf.origin.y + 84.0);
    [_panel setFrame:NSMakeRect(x, y, w, h) display:YES];
}

- (void)show {
    if (!_panel) {
        NSView *g = nil;
        _panel = baldurMakeGlassPanelEx(NSMakeRect(0, 0, _userSize.width, _userSize.height), 22.0, NO, _glassStyle, &g);
        _glass = g;
        _padView = [[BaldurTrackpadSurfaceView alloc] initWithFrame:g.bounds];
        _padView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        __weak typeof(self) weakSelf = self;
        _padView.onCloseRequested = ^{
            BaldurTrackpadOverlayController *s = weakSelf;
            if (!s) return;
            [s hide];
            if (s.onClosed) s.onClosed();
        };
        _padView.onUserResized = ^(NSSize sz) {
            BaldurTrackpadOverlayController *s = weakSelf;
            if (s) s->_userSize = sz;
        };
        [g addSubview:_padView];
    }
    [self syncSettings];
    [self reposition];
    baldurSetGlassActive(_glass, YES);
    [_panel orderFrontRegardless];
    [_padView refreshAccessibilityStatus];
    [_padView setNeedsDisplay:YES];
}

- (void)hide {
    if (!_panel) return;
    baldurSetGlassActive(_glass, NO);
    [_panel orderOut:nil];
    _padView = nil;
    _glass = nil;
    _panel = nil; // Destroyed cleanly when not in Virtual Trackpad mode -> 0% idle CPU
}
@end
