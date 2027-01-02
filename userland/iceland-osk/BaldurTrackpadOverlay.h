// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurTrackpadOverlay.h: Liquid Glass Virtual Trackpad panel for baldur-osk.
// Fixes flashing cursor by:
//   1. Sending relative HID reports via kern.icehid_vptr (no currentQuartzCursor() race,
//      works across built-in & external DP-out displays with native macOS acceleration).
//   2. Installing an on-demand CGEventTap while visible that suppresses absolute
//      touchscreen pointer teleports inside the trackpad canvas (excluding header/close).
// Zero idle CPU when in Direct Touch mode (panel + event tap torn down on hide).
#pragma once

#import "BaldurGlassCommon.h"
#include <sys/sysctl.h>

static inline BOOL baldurPostRelativeVptr(uint8_t btn, int8_t dx, int8_t dy, int8_t wh, int8_t pan) {
    uint64_t val = (uint64_t)(btn & 0x7u)
                 | ((uint64_t)(uint8_t)dx << 8)
                 | ((uint64_t)(uint8_t)dy << 16)
                 | ((uint64_t)(uint8_t)wh << 24)
                 | ((uint64_t)(uint8_t)pan << 32);
    return sysctlbyname("kern.icehid_vptr", NULL, NULL, &val, sizeof(val)) == 0;
}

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
@property (nonatomic, copy) void (^onCloseRequested)(void);
- (void)handlePadTouches:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveTouches;
- (BOOL)shouldSuppressAbsoluteAtQuartzPoint:(CGPoint)qpt;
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
    NSRect _padRect;
    NSRect _leftBtnRect;
    NSRect _rightBtnRect;
    BOOL _draggingWin;
    NSPoint _winDragStartScreen;
    NSRect _winDragStartFrame;

    int _maxTouchCount;
    BOOL _moved;
    BOOL _draggingLeftBtn;
    int _pressedBtn; // -1 none, 0 left, 1 right
    double _remX;
    double _remY;
    NSTimeInterval _gestureStartTime;
    NSTimeInterval _lastTapUpTime;
    NSPoint _gestureStartCentroid;
    NSPoint _lastCentroid;
    NSTimeInterval _lastDirectTouchTime;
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
        _pressedBtn = -1;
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
- (BOOL)hasActiveTouches { return _touchMap.count > 0; }

- (void)layoutZones {
    NSRect b = self.bounds;
    _headerRect = NSMakeRect(0, 0, b.size.width, 36.0);
    _closeBtnRect = NSMakeRect(b.size.width - 32.0, 7.0, 22.0, 22.0);
    CGFloat btnH = 36.0;
    CGFloat padX = 10.0;
    CGFloat btnY = b.size.height - btnH - 10.0;
    CGFloat gap = 1.0;
    CGFloat halfW = (b.size.width - padX * 2.0 - gap) * 0.5;
    _leftBtnRect = NSMakeRect(padX, btnY, halfW, btnH);
    _rightBtnRect = NSMakeRect(padX + halfW + gap, btnY, halfW, btnH);
    _padRect = NSMakeRect(padX, 38.0, b.size.width - padX * 2.0, MAX(40.0, btnY - 46.0));
}

- (BOOL)shouldSuppressAbsoluteAtQuartzPoint:(CGPoint)qpt {
    if (!self.window || !self.window.isVisible) return NO;
    // Convert Quartz global coordinates (top-left origin) to AppKit screen coordinates (bottom-left origin)
    NSScreen *primary = NSScreen.screens.firstObject;
    CGFloat primaryH = primary ? primary.frame.size.height : 0.0;
    if (primaryH <= 0.0) return NO;
    NSPoint appKitScreen = NSMakePoint(qpt.x, primaryH - qpt.y);
    NSRect winFrame = self.window.frame;
    if (!NSPointInRect(appKitScreen, winFrame)) return NO;
    // Convert to flipped view coordinates
    NSPoint winPt = NSMakePoint(appKitScreen.x - winFrame.origin.x, appKitScreen.y - winFrame.origin.y);
    NSPoint viewPt = [self convertPoint:winPt fromView:nil];
    [self layoutZones];
    // Allow header drag & close button touches to pass through normally
    if (NSPointInRect(viewPt, _headerRect)) return NO;
    // Suppress absolute touchscreen events inside the pad canvas & click buttons
    return YES;
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self layoutZones];
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, 22.0, 0.74, 0.24);

    // Centered Liquid Glass grab pill
    NSRect grabR = NSMakeRect(round((b.size.width - 36.0) * 0.5), 6.0, 36.0, 3.5);
    NSBezierPath *grab = [NSBezierPath bezierPathWithRoundedRect:grabR xRadius:1.75 yRadius:1.75];
    [[NSColor colorWithWhite:1.0 alpha:0.32] setFill];
    [grab fill];

    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.78],
    };
    [@"Trackpad · 1-finger move · 2-finger scroll" drawAtPoint:NSMakePoint(14.0, 16.0) withAttributes:ta];

    // Close button (aligned pill circle)
    NSBezierPath *cb = [NSBezierPath bezierPathWithOvalInRect:_closeBtnRect];
    [[NSColor colorWithWhite:1.0 alpha:0.15] setFill];
    [cb fill];
    NSImage *xImg = baldurSymbolImage(@"xmark", 9.5, NSFontWeightBold, [NSColor colorWithWhite:1.0 alpha:0.92]);
    if (xImg) {
        [xImg drawInRect:NSMakeRect(round(NSMidX(_closeBtnRect) - xImg.size.width * 0.5),
                                    round(NSMidY(_closeBtnRect) - xImg.size.height * 0.5),
                                    xImg.size.width, xImg.size.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Center frosted touch surface
    NSBezierPath *pp = [NSBezierPath bezierPathWithRoundedRect:_padRect xRadius:14.0 yRadius:14.0];
    [[NSColor colorWithWhite:1.0 alpha:0.055] setFill];
    [pp fill];
    [[NSColor colorWithWhite:1.0 alpha:0.16] setStroke];
    pp.lineWidth = 0.75;
    [pp stroke];

    // Subtle pointer icon watermark in center
    NSImage *wm = baldurSymbolImage(@"hand.point.up.left.fill", 22.0, NSFontWeightLight, [NSColor colorWithWhite:1.0 alpha:0.12]);
    if (wm) {
        [wm drawInRect:NSMakeRect(round(NSMidX(_padRect) - wm.size.width * 0.5),
                                  round(NSMidY(_padRect) - wm.size.height * 0.5),
                                  wm.size.width, wm.size.height)
              fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Unified bottom Left | Right glass button capsule with 1 pt hairline divider
    NSRect capsuleR = NSUnionRect(_leftBtnRect, _rightBtnRect);
    NSBezierPath *cap = [NSBezierPath bezierPathWithRoundedRect:capsuleR xRadius:12.0 yRadius:12.0];
    [[NSColor colorWithWhite:1.0 alpha:0.10] setFill];
    [cap fill];
    [[NSColor colorWithWhite:1.0 alpha:0.20] setStroke];
    cap.lineWidth = 0.75;
    [cap stroke];

    // Active press highlight
    if (_pressedBtn == 0 || _pressedBtn == 1) {
        NSRect hr = (_pressedBtn == 0) ? _leftBtnRect : _rightBtnRect;
        [NSGraphicsContext saveGraphicsState];
        [cap addClip];
        [[NSColor colorWithWhite:1.0 alpha:0.18] setFill];
        NSRectFill(hr);
        [NSGraphicsContext restoreGraphicsState];
    }

    // 1 pt hairline divider
    [[NSColor colorWithWhite:1.0 alpha:0.18] setFill];
    NSRectFill(NSMakeRect(round(NSMaxX(_leftBtnRect)), capsuleR.origin.y + 7.0, 1.0, capsuleR.size.height - 14.0));

    NSRect btnRects[2] = { _leftBtnRect, _rightBtnRect };
    NSString *btnLabels[2] = { @"Left Click", @"Right Click" };
    for (int i = 0; i < 2; ++i) {
        NSDictionary *ba = @{
            NSFontAttributeName: [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
            NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.90],
        };
        NSSize tsz = [btnLabels[i] sizeWithAttributes:ba];
        [btnLabels[i] drawAtPoint:NSMakePoint(round(NSMidX(btnRects[i]) - tsz.width * 0.5),
                                              round(NSMidY(btnRects[i]) - tsz.height * 0.5))
                   withAttributes:ba];
    }
}

- (CGPoint)currentQuartzCursor {
    CGEventRef ev = CGEventCreate(NULL);
    CGPoint pt = ev ? CGEventGetLocation(ev) : CGPointZero;
    if (ev) CFRelease(ev);
    return pt;
}

- (void)moveCursorByDX:(CGFloat)dx dy:(CGFloat)dy dragging:(BOOL)dragging {
    _remX += dx;
    _remY += dy;
    int ix = (int)trunc(_remX);
    int iy = (int)trunc(_remY);
    if (ix == 0 && iy == 0) return;
    _remX -= ix;
    _remY -= iy;

    uint8_t btn = dragging ? 1u : 0u;
    int remDX = ix, remDY = iy;
    while (remDX != 0 || remDY != 0) {
        int sx = MAX(-127, MIN(127, remDX));
        int sy = MAX(-127, MIN(127, remDY));
        remDX -= sx;
        remDY -= sy;
        if (!baldurPostRelativeVptr(btn, (int8_t)sx, (int8_t)sy, 0, 0)) {
            // Fallback if kernel sysctl unavailable
            CGPoint cur = [self currentQuartzCursor];
            CGPoint next = CGPointMake(cur.x + sx, cur.y + sy);
            CGEventType type = dragging ? kCGEventLeftMouseDragged : kCGEventMouseMoved;
            CGEventRef ev = CGEventCreateMouseEvent(NULL, type, next, kCGMouseButtonLeft);
            if (ev) {
                CGEventSetIntegerValueField(ev, kCGMouseEventDeltaX, sx);
                CGEventSetIntegerValueField(ev, kCGMouseEventDeltaY, sy);
                CGEventPost(kCGHIDEventTap, ev);
                CFRelease(ev);
            }
        }
    }
}

- (void)postClickRight:(BOOL)right {
    uint8_t btn = right ? 2u : 1u;
    if (baldurPostRelativeVptr(btn, 0, 0, 0, 0)) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(12 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            (void)baldurPostRelativeVptr(0, 0, 0, 0, 0);
        });
        return;
    }
    CGPoint pt = [self currentQuartzCursor];
    CGEventType downT = right ? kCGEventRightMouseDown : kCGEventLeftMouseDown;
    CGEventType upT   = right ? kCGEventRightMouseUp   : kCGEventLeftMouseUp;
    CGMouseButton cbtn = right ? kCGMouseButtonRight   : kCGMouseButtonLeft;
    CGEventRef dEv = CGEventCreateMouseEvent(NULL, downT, pt, cbtn);
    CGEventRef uEv = CGEventCreateMouseEvent(NULL, upT, pt, cbtn);
    if (dEv) { CGEventPost(kCGHIDEventTap, dEv); CFRelease(dEv); }
    if (uEv) { CGEventPost(kCGHIDEventTap, uEv); CFRelease(uEv); }
}

- (void)postLeftDragEdge:(BOOL)down {
    if (baldurPostRelativeVptr(down ? 1u : 0u, 0, 0, 0, 0)) return;
    CGPoint pt = [self currentQuartzCursor];
    CGEventRef ev = CGEventCreateMouseEvent(NULL, down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp, pt, kCGMouseButtonLeft);
    if (ev) { CGEventPost(kCGHIDEventTap, ev); CFRelease(ev); }
}

- (void)postScrollDX:(CGFloat)dx dy:(CGFloat)dy {
    CGFloat sign = _naturalScroll ? 1.0 : -1.0;
    int32_t sx = (int32_t)llround(dx * sign * _scrollGain * 1.4);
    int32_t sy = (int32_t)llround(dy * sign * _scrollGain * 1.4);
    if (sx == 0 && sy == 0) return;
    CGEventRef ev = CGEventCreateScrollWheelEvent(NULL, kCGScrollEventUnitPixel, 2, sy, sx);
    if (ev) {
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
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

- (void)flashButton:(int)idx {
    _pressedBtn = idx;
    [self setNeedsDisplay:YES];
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(110 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurTrackpadSurfaceView *s = weakSelf;
        if (s && s->_pressedBtn == idx) {
            s->_pressedBtn = -1;
            [s setNeedsDisplay:YES];
        }
    });
}

- (void)handlePadTouches:(NSEvent *)event phase:(NSTouchPhase)phase {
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
                if (NSPointInRect(p, _headerRect)) {
                    _draggingWin = YES;
                    _winDragStartScreen = [self.window convertPointToScreen:[self convertPoint:p toView:nil]];
                    _winDragStartFrame = self.window.frame;
                    _touchMap[t.identity] = [NSValue valueWithPoint:p];
                    return;
                }
                if (NSPointInRect(p, _leftBtnRect)) {
                    [self flashButton:0];
                    [self postClickRight:NO];
                    return;
                }
                if (NSPointInRect(p, _rightBtnRect)) {
                    [self flashButton:1];
                    [self postClickRight:YES];
                    return;
                }
            }
            _touchMap[t.identity] = [NSValue valueWithPoint:p];
        }
        int cnt = (int)_touchMap.count;
        if (wasEmpty) {
            _maxTouchCount = cnt;
            _moved = NO;
            _remX = 0.0;
            _remY = 0.0;
            _gestureStartTime = _lastDirectTouchTime;
            _gestureStartCentroid = [self centroidOfActiveTouches];
            _lastCentroid = _gestureStartCentroid;
            if (_tapDrag && cnt == 1 && (_lastDirectTouchTime - _lastTapUpTime) < 0.28) {
                _draggingLeftBtn = YES;
                [self postLeftDragEdge:YES];
            }
        } else {
            if (cnt > _maxTouchCount) _maxTouchCount = cnt;
            _lastCentroid = [self centroidOfActiveTouches];
        }
    } else if (phase == NSTouchPhaseMoved) {
        for (NSTouch *t in touches) {
            if (_touchMap[t.identity]) {
                _touchMap[t.identity] = [NSValue valueWithPoint:[t locationInView:self]];
            }
        }
        if (_draggingWin) {
            NSTouch *t = touches.anyObject;
            if (t) {
                NSPoint p = [t locationInView:self];
                NSPoint scr = [self.window convertPointToScreen:[self convertPoint:p toView:nil]];
                [self.window setFrameOrigin:NSMakePoint(_winDragStartFrame.origin.x + (scr.x - _winDragStartScreen.x),
                                                        _winDragStartFrame.origin.y + (scr.y - _winDragStartScreen.y))];
            }
            return;
        }
        NSPoint c = [self centroidOfActiveTouches];
        CGFloat dx = c.x - _lastCentroid.x;
        CGFloat dy = c.y - _lastCentroid.y;
        _lastCentroid = c;
        if (hypot(c.x - _gestureStartCentroid.x, c.y - _gestureStartCentroid.y) > 4.5) _moved = YES;
        if (_touchMap.count == 1) {
            [self moveCursorByDX:dx * _trackingGain * 1.65 dy:dy * _trackingGain * 1.65 dragging:_draggingLeftBtn];
        } else if (_touchMap.count >= 2) {
            [self postScrollDX:dx * 1.8 dy:dy * 1.8];
        }
    } else if (phase == NSTouchPhaseEnded || phase == NSTouchPhaseCancelled) {
        for (NSTouch *t in touches) [_touchMap removeObjectForKey:t.identity];
        if (_touchMap.count == 0) {
            if (_draggingWin) { _draggingWin = NO; return; }
            if (_draggingLeftBtn) {
                [self postLeftDragEdge:NO];
                _draggingLeftBtn = NO;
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
        } else {
            _lastCentroid = [self centroidOfActiveTouches];
        }
    }
}

// Mouse fallback for header drag / close button / clicks
- (void)mouseDown:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self layoutZones];
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (NSPointInRect(p, _closeBtnRect)) {
        if (self.onCloseRequested) self.onCloseRequested();
        return;
    }
    if (NSPointInRect(p, _headerRect)) {
        _draggingWin = YES;
        _winDragStartScreen = [NSEvent mouseLocation];
        _winDragStartFrame = self.window.frame;
    } else if (NSPointInRect(p, _leftBtnRect)) {
        [self flashButton:0];
        [self postClickRight:NO];
    } else if (NSPointInRect(p, _rightBtnRect)) {
        [self flashButton:1];
        [self postClickRight:YES];
    }
}

- (void)mouseDragged:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    if (_draggingWin) {
        NSPoint scr = [NSEvent mouseLocation];
        [self.window setFrameOrigin:NSMakePoint(_winDragStartFrame.origin.x + (scr.x - _winDragStartScreen.x),
                                                _winDragStartFrame.origin.y + (scr.y - _winDragStartScreen.y))];
    }
}

- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    _draggingWin = NO;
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
@property (nonatomic, copy) void (^onClosed)(void);
- (void)show;
- (void)hide;
- (void)syncSettings;
- (void)reposition;
- (void)reenableSuppressTap;
@end

static CGEventRef baldurTouchSuppressCallback(CGEventTapProxy proxy, CGEventType type,
                                              CGEventRef event, void *refcon) {
    (void)proxy;
    BaldurTrackpadOverlayController *ctrl = (__bridge BaldurTrackpadOverlayController *)refcon;
    if (!ctrl) return event;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        [ctrl reenableSuppressTap];
        return event;
    }
    if (!event || !ctrl.visible) return event;
    // Allow our own relative HID pointer events (non-zero delta from hardware/virtual mouse) unless
    // the event is an absolute touchscreen teleport (zero delta OR touch-originated inside pad canvas).
    int64_t dx = CGEventGetIntegerValueField(event, kCGMouseEventDeltaX);
    int64_t dy = CGEventGetIntegerValueField(event, kCGMouseEventDeltaY);
    if (dx != 0 || dy != 0) return event;
    CGPoint loc = CGEventGetLocation(event);
    BaldurTrackpadSurfaceView *pv = [ctrl valueForKey:@"_padView"];
    if (pv && [pv shouldSuppressAbsoluteAtQuartzPoint:loc]) {
        return NULL; // Prevent cursor teleport/flash into trackpad box
    }
    return event;
}

@implementation BaldurTrackpadOverlayController {
    NSPanel *_panel;
    NSVisualEffectView *_glass;
    BaldurTrackpadSurfaceView *_padView;
    CFMachPortRef _touchSuppressTap;
    CFRunLoopSourceRef _touchSuppressSrc;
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
    }
    return self;
}

- (BOOL)visible { return _panel != nil && _panel.isVisible; }

- (void)enableSuppressTap {
    if (_touchSuppressTap) return;
    CGEventMask mask = CGEventMaskBit(kCGEventLeftMouseDown)
                     | CGEventMaskBit(kCGEventLeftMouseDragged)
                     | CGEventMaskBit(kCGEventLeftMouseUp)
                     | CGEventMaskBit(kCGEventMouseMoved);
    _touchSuppressTap = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault,
                                         mask, baldurTouchSuppressCallback, (__bridge void *)self);
    if (_touchSuppressTap) {
        _touchSuppressSrc = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, _touchSuppressTap, 0);
        if (_touchSuppressSrc) {
            CFRunLoopAddSource(CFRunLoopGetMain(), _touchSuppressSrc, kCFRunLoopCommonModes);
            CGEventTapEnable(_touchSuppressTap, true);
        }
    }
}

- (void)reenableSuppressTap {
    if (_touchSuppressTap) CGEventTapEnable(_touchSuppressTap, true);
}

- (void)disableSuppressTap {
    if (_touchSuppressTap) {
        CGEventTapEnable(_touchSuppressTap, false);
        if (_touchSuppressSrc) {
            CFRunLoopRemoveSource(CFRunLoopGetMain(), _touchSuppressSrc, kCFRunLoopCommonModes);
            CFRelease(_touchSuppressSrc);
            _touchSuppressSrc = NULL;
        }
        CFMachPortInvalidate(_touchSuppressTap);
        CFRelease(_touchSuppressTap);
        _touchSuppressTap = NULL;
    }
}

- (void)syncSettings {
    if (!_padView) return;
    _padView.trackingGain = _trackingGain;
    _padView.scrollGain = _scrollGain;
    _padView.naturalScroll = _naturalScroll;
    _padView.tapToClick = _tapToClick;
    _padView.twoFingerRightClick = _twoFingerRightClick;
    _padView.tapDrag = _tapDrag;
}

- (void)reposition {
    if (!_panel) return;
    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
    CGFloat w = MIN(380.0, vf.size.width - 28.0);
    CGFloat h = MIN(260.0, vf.size.height * 0.34);
    CGFloat x = round(NSMaxX(vf) - w - 18.0);
    CGFloat y = round(vf.origin.y + 84.0);
    [_panel setFrame:NSMakeRect(x, y, w, h) display:YES];
}

- (void)show {
    if (!_panel) {
        NSVisualEffectView *g = nil;
        _panel = baldurMakeGlassPanel(NSMakeRect(0, 0, 360, 248), 22.0, NO, &g);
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
        [g addSubview:_padView];
    }
    [self syncSettings];
    [self reposition];
    _glass.state = NSVisualEffectStateActive;
    [_panel orderFrontRegardless];
    [self enableSuppressTap];
}

- (void)hide {
    [self disableSuppressTap];
    if (!_panel) return;
    _glass.state = NSVisualEffectStateInactive;
    [_panel orderOut:nil];
    _padView = nil;
    _glass = nil;
    _panel = nil; // Destroyed cleanly when not in Virtual Trackpad mode -> 0% idle CPU
}
@end
