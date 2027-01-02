// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurTrackpadOverlay.h: Liquid Glass Virtual Trackpad panel for baldur-osk.
// Zero-flash, fully responsive trackpad architecture:
//   - When the on-demand kCGHIDEventTap is active, touchscreen absolute events inside
//     the trackpad canvas, right-edge scroll strip, and Left/Right buttons are swallowed
//     (preventing cursor teleport/flash) and translated directly into relative HID reports
//     via kern.icehid_vptr (plus pixel scroll wheel events on the scroll strip).
//   - Self-emitted virtual pointer events are tracked and passed straight through so
//     movement, clicks, and tap-drags work smoothly across built-in & DP-out displays.
//   - Falls back to BaldurTrackpadTouchGR automatically if the CGEventTap is unavailable.
//   - Panel & event tap are torn down completely on hide (0% idle CPU).
#pragma once

#import "BaldurGlassCommon.h"
#include <sys/sysctl.h>

typedef NS_ENUM(NSInteger, BaldurPadZone) {
    kPadZoneNone = 0,
    kPadZoneOutside,
    kPadZoneHeader,
    kPadZonePad,
    kPadZoneScrollStrip,
    kPadZoneLeftBtn,
    kPadZoneRightBtn,
};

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
@property (nonatomic, assign) BOOL tapActive;            // YES when kCGHIDEventTap drives input
@property (nonatomic, copy) void (^onCloseRequested)(void);

// Self-event tracking so our own kern.icehid_vptr events bypass tap suppression
@property (nonatomic, assign) int vptrExpectedDown;
@property (nonatomic, assign) int vptrExpectedUp;
@property (nonatomic, assign) NSTimeInterval lastVptrBtnTime;
@property (nonatomic, assign) NSTimeInterval lastVptrMoveTime;
@property (nonatomic, assign) int64_t lastVptrDX;
@property (nonatomic, assign) int64_t lastVptrDY;
@property (nonatomic, assign) uint8_t currentVptrBtn;

// Tap-driven active gesture state
@property (nonatomic, assign) BaldurPadZone tapZone;
@property (nonatomic, assign) CGPoint tapStartQpt;
@property (nonatomic, assign) CGPoint tapLastQpt;
@property (nonatomic, assign) NSTimeInterval tapStartTime;
@property (nonatomic, assign) BOOL tapMoved;
@property (nonatomic, assign) BOOL draggingLeftBtn;
@property (nonatomic, assign) NSTimeInterval lastTapUpTime;

- (void)handlePadTouches:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveTouches;
- (BaldurPadZone)zoneAtQuartzPoint:(CGPoint)qpt;
- (NSRect)windowFrameSafe;
- (void)sendVptrBtn:(uint8_t)btn dx:(int8_t)dx dy:(int8_t)dy;
- (void)resetPendingMove;
- (void)moveCursorByDX:(CGFloat)dx dy:(CGFloat)dy dragging:(BOOL)dragging;
- (void)postClickRight:(BOOL)right;
- (void)postLeftDragEdge:(BOOL)down;
- (void)postScrollDX:(CGFloat)dx dy:(CGFloat)dy;
- (void)flashButton:(int)idx;
- (void)setButtonPressed:(int)idx;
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
    if (self.padView.tapActive) return;
    [self.padView handlePadTouches:event phase:NSTouchPhaseBegan];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
    else if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesMovedWithEvent:(NSEvent *)event {
    if (self.padView.tapActive) return;
    [self.padView handlePadTouches:event phase:NSTouchPhaseMoved];
    if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesEndedWithEvent:(NSEvent *)event {
    if (self.padView.tapActive) return;
    [self.padView handlePadTouches:event phase:NSTouchPhaseEnded];
    if (![self.padView hasActiveTouches]) self.state = NSGestureRecognizerStateEnded;
}
- (void)touchesCancelledWithEvent:(NSEvent *)event {
    if (self.padView.tapActive) return;
    [self.padView handlePadTouches:event phase:NSTouchPhaseCancelled];
    if (![self.padView hasActiveTouches]) self.state = NSGestureRecognizerStateCancelled;
}
@end

@implementation BaldurTrackpadSurfaceView {
    NSMutableDictionary<id, NSValue *> *_touchMap;
    NSRect _headerRect;
    NSRect _closeBtnRect;
    NSRect _padRect;
    NSRect _scrollStripRect;
    NSRect _leftBtnRect;
    NSRect _rightBtnRect;
    BOOL _draggingWin;
    NSPoint _winDragStartScreen;
    NSRect _winDragStartFrame;

    int _maxTouchCount;
    BOOL _moved;
    int _pressedBtn; // -1 none, 0 left, 1 right
    double _remX;
    double _remY;
    NSTimeInterval _gestureStartTime;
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
        _tapZone = kPadZoneNone;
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
    _closeBtnRect = NSMakeRect(round(b.size.width - 32.0), 7.0, 22.0, 22.0);
    CGFloat btnH = 38.0;
    CGFloat padX = 10.0;
    CGFloat btnY = round(b.size.height - btnH - 10.0);
    CGFloat gap = 1.0;
    CGFloat halfW = round((b.size.width - padX * 2.0 - gap) * 0.5);
    _leftBtnRect = NSMakeRect(padX, btnY, halfW, btnH);
    _rightBtnRect = NSMakeRect(padX + halfW + gap, btnY, b.size.width - padX * 2.0 - halfW - gap, btnH);
    CGFloat padTop = 38.0;
    CGFloat padH = MAX(48.0, btnY - padTop - 8.0);
    NSRect fullPad = NSMakeRect(padX, padTop, b.size.width - padX * 2.0, padH);
    CGFloat stripW = 24.0;
    _scrollStripRect = NSMakeRect(NSMaxX(fullPad) - stripW, padTop, stripW, padH);
    _padRect = fullPad;
}

- (NSRect)windowFrameSafe {
    return self.window ? self.window.frame : NSZeroRect;
}

- (BaldurPadZone)zoneAtQuartzPoint:(CGPoint)qpt {
    if (!self.window || !self.window.isVisible) return kPadZoneOutside;
    NSScreen *primary = NSScreen.screens.firstObject;
    CGFloat primaryH = primary ? primary.frame.size.height : 0.0;
    if (primaryH <= 0.0) return kPadZoneOutside;
    NSPoint appKitScreen = NSMakePoint(qpt.x, primaryH - qpt.y);
    NSRect winFrame = self.window.frame;
    if (!NSPointInRect(appKitScreen, winFrame)) return kPadZoneOutside;
    NSPoint winPt = NSMakePoint(appKitScreen.x - winFrame.origin.x, appKitScreen.y - winFrame.origin.y);
    NSPoint viewPt = [self convertPoint:winPt fromView:nil];
    [self layoutZones];
    if (NSPointInRect(viewPt, _headerRect)) return kPadZoneHeader;
    if (NSPointInRect(viewPt, _leftBtnRect)) return kPadZoneLeftBtn;
    if (NSPointInRect(viewPt, _rightBtnRect)) return kPadZoneRightBtn;
    if (NSPointInRect(viewPt, _scrollStripRect)) return kPadZoneScrollStrip;
    if (NSPointInRect(viewPt, _padRect)) return kPadZonePad;
    return kPadZonePad;
}

- (void)resetPendingMove {
    _remX = 0.0;
    _remY = 0.0;
}

- (void)sendVptrBtn:(uint8_t)btn dx:(int8_t)dx dy:(int8_t)dy {
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    uint8_t prev = _currentVptrBtn;
    if (dx != 0 || dy != 0) {
        _lastVptrMoveTime = now;
        _lastVptrDX = dx;
        _lastVptrDY = dy;
    }
    if ((btn & 1u) && !(prev & 1u)) {
        _vptrExpectedDown++;
        _lastVptrBtnTime = now;
    } else if (!(btn & 1u) && (prev & 1u)) {
        _vptrExpectedUp++;
        _lastVptrBtnTime = now;
    }
    if (baldurPostRelativeVptr(btn, dx, dy, 0, 0)) {
        _currentVptrBtn = btn;
    } else {
        // Roll back expectations if kernel sysctl failed
        if ((btn & 1u) && !(prev & 1u) && _vptrExpectedDown > 0) _vptrExpectedDown--;
        if (!(btn & 1u) && (prev & 1u) && _vptrExpectedUp > 0) _vptrExpectedUp--;
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self layoutZones];
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, 24.0, 0.76, 0.26);

    // Centered Liquid Glass grab pill
    NSRect grabR = NSMakeRect(round((b.size.width - 40.0) * 0.5), 6.0, 40.0, 4.0);
    NSBezierPath *grab = [NSBezierPath bezierPathWithRoundedRect:grabR xRadius:2.0 yRadius:2.0];
    [[NSColor colorWithWhite:1.0 alpha:0.34] setFill];
    [grab fill];

    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.80],
    };
    [@"Trackpad · Edge Scroll" drawAtPoint:NSMakePoint(14.0, 16.0) withAttributes:ta];

    // Close button (aligned pill circle)
    NSBezierPath *cb = [NSBezierPath bezierPathWithOvalInRect:_closeBtnRect];
    [[NSColor colorWithWhite:1.0 alpha:0.16] setFill];
    [cb fill];
    [[NSColor colorWithWhite:1.0 alpha:0.20] setStroke];
    cb.lineWidth = 0.6;
    [cb stroke];
    NSImage *xImg = baldurSymbolImage(@"xmark", 9.5, NSFontWeightBold, [NSColor colorWithWhite:1.0 alpha:0.94]);
    if (xImg) {
        [xImg drawInRect:NSMakeRect(round(NSMidX(_closeBtnRect) - xImg.size.width * 0.5),
                                    round(NSMidY(_closeBtnRect) - xImg.size.height * 0.5),
                                    xImg.size.width, xImg.size.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Center frosted touch surface with subtle specular rim
    NSBezierPath *pp = [NSBezierPath bezierPathWithRoundedRect:_padRect xRadius:15.0 yRadius:15.0];
    [[NSColor colorWithWhite:1.0 alpha:0.06] setFill];
    [pp fill];
    [[NSColor colorWithWhite:1.0 alpha:0.18] setStroke];
    pp.lineWidth = 0.75;
    [pp stroke];

    // Subtle right-edge scroll strip divider + thumb indicator
    CGFloat divX = round(_scrollStripRect.origin.x);
    [[NSColor colorWithWhite:1.0 alpha:0.12] setFill];
    NSRectFill(NSMakeRect(divX, _scrollStripRect.origin.y + 12.0, 1.0, MAX(12.0, _scrollStripRect.size.height - 24.0)));
    CGFloat thumbH = MIN(56.0, MAX(24.0, _scrollStripRect.size.height * 0.34));
    NSRect thumbR = NSMakeRect(round(NSMidX(_scrollStripRect) - 2.0),
                               round(NSMidY(_scrollStripRect) - thumbH * 0.5),
                               4.0, thumbH);
    NSBezierPath *thumbP = [NSBezierPath bezierPathWithRoundedRect:thumbR xRadius:2.0 yRadius:2.0];
    [[NSColor colorWithWhite:1.0 alpha:0.24] setFill];
    [thumbP fill];

    // Subtle pointer icon watermark centered in main pad area (left of scroll strip)
    CGFloat mainW = MAX(40.0, _scrollStripRect.origin.x - _padRect.origin.x);
    NSImage *wm = baldurSymbolImage(@"cursorarrow.motionlines", 22.0, NSFontWeightLight, [NSColor colorWithWhite:1.0 alpha:0.16]);
    if (!wm) wm = baldurSymbolImage(@"hand.point.up.left.fill", 22.0, NSFontWeightLight, [NSColor colorWithWhite:1.0 alpha:0.14]);
    if (wm) {
        [wm drawInRect:NSMakeRect(round(_padRect.origin.x + (mainW - wm.size.width) * 0.5),
                                  round(NSMidY(_padRect) - wm.size.height * 0.5),
                                  wm.size.width, wm.size.height)
              fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Unified bottom Left | Right glass button capsule with 1 pt hairline divider
    NSRect capsuleR = NSUnionRect(_leftBtnRect, _rightBtnRect);
    NSBezierPath *cap = [NSBezierPath bezierPathWithRoundedRect:capsuleR xRadius:13.0 yRadius:13.0];
    [[NSColor colorWithWhite:1.0 alpha:0.11] setFill];
    [cap fill];
    [[NSColor colorWithWhite:1.0 alpha:0.22] setStroke];
    cap.lineWidth = 0.75;
    [cap stroke];

    if (_pressedBtn == 0 || _pressedBtn == 1) {
        [NSGraphicsContext saveGraphicsState];
        [cap addClip];
        NSRect hr = (_pressedBtn == 0) ? _leftBtnRect : _rightBtnRect;
        [[NSColor colorWithWhite:1.0 alpha:0.22] setFill];
        NSRectFill(hr);
        [NSGraphicsContext restoreGraphicsState];
    }

    // 1 pt hairline divider
    [[NSColor colorWithWhite:1.0 alpha:0.20] setFill];
    NSRectFill(NSMakeRect(round(NSMaxX(_leftBtnRect)), capsuleR.origin.y + 8.0, 1.0, capsuleR.size.height - 16.0));

    NSRect btnRects[2] = { _leftBtnRect, _rightBtnRect };
    NSString *btnLabels[2] = { @"Left Click", @"Right Click" };
    for (int i = 0; i < 2; ++i) {
        NSDictionary *ba = @{
            NSFontAttributeName: [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
            NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.92],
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
        [self sendVptrBtn:btn dx:(int8_t)sx dy:(int8_t)sy];
    }
}

- (void)postClickRight:(BOOL)right {
    uint8_t btn = right ? 2u : 1u;
    [self sendVptrBtn:btn dx:0 dy:0];
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(15 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurTrackpadSurfaceView *s = weakSelf;
        if (s) [s sendVptrBtn:0 dx:0 dy:0];
    });
}

- (void)postLeftDragEdge:(BOOL)down {
    [self sendVptrBtn:(down ? 1u : 0u) dx:0 dy:0];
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

- (void)setButtonPressed:(int)idx {
    if (_pressedBtn != idx) {
        _pressedBtn = idx;
        dispatch_async(dispatch_get_main_queue(), ^{
            [self setNeedsDisplay:YES];
        });
    }
}

- (void)flashButton:(int)idx {
    [self setButtonPressed:idx];
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(120 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurTrackpadSurfaceView *s = weakSelf;
        if (s && s->_pressedBtn == idx) {
            s->_pressedBtn = -1;
            [s setNeedsDisplay:YES];
        }
    });
}

// Fallback NSTouch handler (used only when kCGHIDEventTap could not be created)
- (void)handlePadTouches:(NSEvent *)event phase:(NSTouchPhase)phase {
    if (_tapActive) return;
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

// Mouse handlers for header drag & close button (always active; pad/buttons handled by tap when active)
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
        return;
    }
    if (_tapActive) return;
    if (NSPointInRect(p, _leftBtnRect)) {
        [self flashButton:0];
        [self postClickRight:NO];
    } else if (NSPointInRect(p, _rightBtnRect)) {
        [self flashButton:1];
        [self postClickRight:YES];
    }
}

- (void)mouseDragged:(NSEvent *)event {
    (void)event;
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
- (BaldurTrackpadSurfaceView *)padView;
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
    BaldurTrackpadSurfaceView *pv = [ctrl padView];
    if (!pv) return event;

    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    CGPoint qpt = CGEventGetLocation(event);
    int64_t dx = CGEventGetIntegerValueField(event, kCGMouseEventDeltaX);
    int64_t dy = CGEventGetIntegerValueField(event, kCGMouseEventDeltaY);
    BaldurPadZone zone = [pv zoneAtQuartzPoint:qpt];

    if (type == kCGEventMouseMoved) {
        // Always let our own relative HID pointer moves (or any non-zero delta move) through
        if (dx != 0 || dy != 0) return event;
        if ((now - pv.lastVptrMoveTime) < 0.05) return event;
        if (zone == kPadZonePad || zone == kPadZoneScrollStrip ||
            zone == kPadZoneLeftBtn || zone == kPadZoneRightBtn) {
            return NULL;
        }
        return event;
    }

    if (type == kCGEventLeftMouseDown) {
        // Pass through our own virtual left-button down event
        if (pv.vptrExpectedDown > 0 && (now - pv.lastVptrBtnTime) < 0.12 &&
            (zone == kPadZoneOutside || zone == kPadZoneHeader || (now - pv.lastVptrBtnTime) < 0.035)) {
            pv.vptrExpectedDown--;
            return event;
        }
        // Outside or header: let native click/drag/close proceed untouched
        if (zone == kPadZoneOutside || zone == kPadZoneHeader) {
            return event;
        }
        // Clean up any stale prior tap state
        if (pv.tapZone != kPadZoneNone) {
            if (pv.draggingLeftBtn || pv.tapZone == kPadZoneLeftBtn || pv.tapZone == kPadZoneRightBtn) {
                [pv sendVptrBtn:0 dx:0 dy:0];
            }
            pv.draggingLeftBtn = NO;
            [pv setButtonPressed:-1];
            pv.tapZone = kPadZoneNone;
        }
        if (zone == kPadZoneLeftBtn) {
            pv.tapZone = kPadZoneLeftBtn;
            [pv setButtonPressed:0];
            [pv sendVptrBtn:1 dx:0 dy:0];
            return NULL;
        }
        if (zone == kPadZoneRightBtn) {
            pv.tapZone = kPadZoneRightBtn;
            [pv setButtonPressed:1];
            [pv sendVptrBtn:2 dx:0 dy:0];
            return NULL;
        }
        if (zone == kPadZoneScrollStrip) {
            pv.tapZone = kPadZoneScrollStrip;
            pv.tapLastQpt = qpt;
            pv.tapStartQpt = qpt;
            pv.tapStartTime = now;
            pv.tapMoved = NO;
            return NULL;
        }
        // Main trackpad surface
        pv.tapZone = kPadZonePad;
        pv.tapStartQpt = qpt;
        pv.tapLastQpt = qpt;
        pv.tapStartTime = now;
        pv.tapMoved = NO;
        [pv resetPendingMove];
        if (pv.tapDrag && (now - pv.lastTapUpTime) < 0.28) {
            pv.draggingLeftBtn = YES;
            [pv sendVptrBtn:1 dx:0 dy:0];
        }
        return NULL;
    }

    if (type == kCGEventLeftMouseDragged) {
        if (pv.tapZone == kPadZoneNone) return event;
        // Let our own virtual drag events pass through to the target app
        NSRect winFrame = [pv windowFrameSafe];
        NSScreen *primary = NSScreen.screens.firstObject;
        CGFloat primaryH = primary ? primary.frame.size.height : 0.0;
        if (primaryH > 0.0 && !NSIsEmptyRect(winFrame)) {
            NSPoint appKitPt = NSMakePoint(qpt.x, primaryH - qpt.y);
            if (!NSPointInRect(appKitPt, NSInsetRect(winFrame, -36.0, -36.0))) {
                return event;
            }
        }
        if ((pv.draggingLeftBtn || pv.tapZone == kPadZoneLeftBtn) &&
            dx == pv.lastVptrDX && dy == pv.lastVptrDY && (dx != 0 || dy != 0) &&
            (now - pv.lastVptrMoveTime) < 0.04) {
            return event;
        }
        // Consume finger drag and translate to relative pointer move or vertical scroll
        if (pv.tapZone == kPadZonePad) {
            CGFloat mdx = qpt.x - pv.tapLastQpt.x;
            CGFloat mdy = qpt.y - pv.tapLastQpt.y;
            pv.tapLastQpt = qpt;
            if (hypot(qpt.x - pv.tapStartQpt.x, qpt.y - pv.tapStartQpt.y) > 4.5) {
                pv.tapMoved = YES;
            }
            [pv moveCursorByDX:mdx * pv.trackingGain * 1.65
                            dy:mdy * pv.trackingGain * 1.65
                      dragging:pv.draggingLeftBtn];
        } else if (pv.tapZone == kPadZoneScrollStrip) {
            CGFloat mdy = qpt.y - pv.tapLastQpt.y;
            pv.tapLastQpt = qpt;
            [pv postScrollDX:0 dy:mdy * 1.8];
        }
        return NULL;
    }

    if (type == kCGEventLeftMouseUp) {
        // Pass through our own virtual left-button up event
        if (pv.vptrExpectedUp > 0 && (now - pv.lastVptrBtnTime) < 0.12 &&
            (zone == kPadZoneOutside || zone == kPadZoneHeader || (now - pv.lastVptrBtnTime) < 0.035)) {
            pv.vptrExpectedUp--;
            return event;
        }
        if (pv.tapZone == kPadZoneNone) return event;
        BaldurPadZone prevZone = pv.tapZone;
        pv.tapZone = kPadZoneNone;
        [pv setButtonPressed:-1];

        if (prevZone == kPadZoneLeftBtn || prevZone == kPadZoneRightBtn) {
            [pv sendVptrBtn:0 dx:0 dy:0];
            return NULL;
        }
        if (prevZone == kPadZonePad) {
            if (pv.draggingLeftBtn) {
                [pv sendVptrBtn:0 dx:0 dy:0];
                pv.draggingLeftBtn = NO;
            } else if (!pv.tapMoved && (now - pv.tapStartTime) < 0.30 && pv.tapToClick) {
                [pv postClickRight:NO];
                pv.lastTapUpTime = now;
            }
        }
        return NULL;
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
- (BaldurTrackpadSurfaceView *)padView { return _padView; }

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
    if (_padView) _padView.tapActive = (_touchSuppressTap != NULL);
    oskLog("BaldurTrackpad: show tap=%p", _touchSuppressTap);
}

- (void)reenableSuppressTap {
    if (_touchSuppressTap) CGEventTapEnable(_touchSuppressTap, true);
}

- (void)disableSuppressTap {
    if (_padView) {
        if (_padView.draggingLeftBtn || _padView.currentVptrBtn != 0) {
            [_padView sendVptrBtn:0 dx:0 dy:0];
        }
        _padView.draggingLeftBtn = NO;
        _padView.tapZone = kPadZoneNone;
        _padView.tapActive = NO;
    }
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
    CGFloat w = MIN(384.0, vf.size.width - 28.0);
    CGFloat h = MIN(264.0, vf.size.height * 0.34);
    CGFloat x = round(NSMaxX(vf) - w - 18.0);
    CGFloat y = round(vf.origin.y + 84.0);
    [_panel setFrame:NSMakeRect(x, y, w, h) display:YES];
}

- (void)show {
    if (!_panel) {
        NSVisualEffectView *g = nil;
        _panel = baldurMakeGlassPanel(NSMakeRect(0, 0, 368, 252), 24.0, NO, &g);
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
