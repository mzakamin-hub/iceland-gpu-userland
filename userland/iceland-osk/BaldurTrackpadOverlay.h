// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurTrackpadOverlay.h: Optional Liquid Glass Virtual Trackpad panel for baldur-osk.
// Zero idle CPU when in Direct Touch mode (panel is NOT instantiated until Virtual Trackpad
// mode is explicitly enabled from the Liquid Glass Control Center, and is torn down on exit).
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
@property (nonatomic, copy) void (^onCloseRequested)(void);
- (void)handlePadTouches:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveTouches;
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
    NSRect _leftBtnRect;
    NSRect _rightBtnRect;
    BOOL _draggingWin;
    NSPoint _winDragStartScreen;
    NSRect _winDragStartFrame;

    int _maxTouchCount;
    BOOL _moved;
    BOOL _draggingLeftBtn;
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
    _headerRect = NSMakeRect(0, 0, b.size.width, 32.0);
    _closeBtnRect = NSMakeRect(b.size.width - 30.0, 5.0, 22.0, 22.0);
    CGFloat btnH = 34.0;
    CGFloat halfW = (b.size.width - 24.0) * 0.5;
    _leftBtnRect = NSMakeRect(10.0, b.size.height - btnH - 8.0, halfW, btnH);
    _rightBtnRect = NSMakeRect(14.0 + halfW, b.size.height - btnH - 8.0, halfW, btnH);
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self layoutZones];
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, 20.0, 0.72, 0.24);

    // Header pill & title
    NSBezierPath *grab = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(b.size.width * 0.5 - 24.0, 7.0, 48.0, 3.5)
                                                         xRadius:1.75 yRadius:1.75];
    [[NSColor colorWithWhite:1.0 alpha:0.35] setFill];
    [grab fill];

    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.86],
    };
    [@"Virtual Trackpad · 1-Finger Move · 2-Finger Scroll" drawAtPoint:NSMakePoint(14.0, 14.0) withAttributes:ta];

    // Close button
    NSBezierPath *cb = [NSBezierPath bezierPathWithOvalInRect:_closeBtnRect];
    [[NSColor colorWithWhite:1.0 alpha:0.16] setFill];
    [cb fill];
    NSImage *xImg = baldurSymbolImage(@"xmark", 10.0, NSFontWeightBold, [NSColor whiteColor]);
    if (xImg) {
        [xImg drawInRect:NSMakeRect(NSMidX(_closeBtnRect) - xImg.size.width * 0.5,
                                    NSMidY(_closeBtnRect) - xImg.size.height * 0.5,
                                    xImg.size.width, xImg.size.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Center touch area subtle inner border
    NSRect padR = NSMakeRect(10.0, 36.0, b.size.width - 20.0, b.size.height - 86.0);
    NSBezierPath *pp = [NSBezierPath bezierPathWithRoundedRect:padR xRadius:14.0 yRadius:14.0];
    [[NSColor colorWithWhite:1.0 alpha:0.06] setFill];
    [pp fill];
    [[NSColor colorWithWhite:1.0 alpha:0.14] setStroke];
    pp.lineWidth = 0.75;
    [pp stroke];

    // Subtle pointer icon watermark in center
    NSImage *wm = baldurSymbolImage(@"hand.point.up.left.fill", 24.0, NSFontWeightLight, [NSColor colorWithWhite:1.0 alpha:0.14]);
    if (wm) {
        [wm drawInRect:NSMakeRect(NSMidX(padR) - wm.size.width * 0.5,
                                  NSMidY(padR) - wm.size.height * 0.5,
                                  wm.size.width, wm.size.height)
              fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    // Bottom Left / Right Click glass buttons
    NSRect btnRects[2] = { _leftBtnRect, _rightBtnRect };
    NSString *btnLabels[2] = { @"Left Click", @"Right Click" };
    for (int i = 0; i < 2; ++i) {
        NSBezierPath *bp = [NSBezierPath bezierPathWithRoundedRect:btnRects[i] xRadius:10.0 yRadius:10.0];
        [[NSColor colorWithWhite:1.0 alpha:0.12] setFill];
        [bp fill];
        [[NSColor colorWithWhite:1.0 alpha:0.18] setStroke];
        bp.lineWidth = 0.65;
        [bp stroke];
        NSDictionary *ba = @{
            NSFontAttributeName: [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
            NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.90],
        };
        NSSize tsz = [btnLabels[i] sizeWithAttributes:ba];
        [btnLabels[i] drawAtPoint:NSMakePoint(NSMidX(btnRects[i]) - tsz.width * 0.5,
                                              NSMidY(btnRects[i]) - tsz.height * 0.5)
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
    CGPoint cur = [self currentQuartzCursor];
    CGDirectDisplayID d = baldurBuiltinDisplay();
    CGRect bounds = CGDisplayBounds(d);
    CGPoint next = CGPointMake(MAX(bounds.origin.x, MIN(CGRectGetMaxX(bounds) - 1.0, cur.x + dx)),
                               MAX(bounds.origin.y, MIN(CGRectGetMaxY(bounds) - 1.0, cur.y + dy)));
    CGEventType type = dragging ? kCGEventLeftMouseDragged : kCGEventMouseMoved;
    CGEventRef ev = CGEventCreateMouseEvent(NULL, type, next, kCGMouseButtonLeft);
    if (ev) {
        CGEventSetIntegerValueField(ev, kCGMouseEventDeltaX, (int64_t)llround(dx));
        CGEventSetIntegerValueField(ev, kCGMouseEventDeltaY, (int64_t)llround(dy));
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

- (void)postClickRight:(BOOL)right {
    CGPoint pt = [self currentQuartzCursor];
    CGEventType downT = right ? kCGEventRightMouseDown : kCGEventLeftMouseDown;
    CGEventType upT   = right ? kCGEventRightMouseUp   : kCGEventLeftMouseUp;
    CGMouseButton btn = right ? kCGMouseButtonRight    : kCGMouseButtonLeft;
    CGEventRef dEv = CGEventCreateMouseEvent(NULL, downT, pt, btn);
    CGEventRef uEv = CGEventCreateMouseEvent(NULL, upT, pt, btn);
    if (dEv) { CGEventPost(kCGHIDEventTap, dEv); CFRelease(dEv); }
    if (uEv) { CGEventPost(kCGHIDEventTap, uEv); CFRelease(uEv); }
}

- (void)postLeftDragEdge:(BOOL)down {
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
                    [self postClickRight:NO];
                    return;
                }
                if (NSPointInRect(p, _rightBtnRect)) {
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
            NSTouch *t = [touches anyObject];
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

// Mouse fallback for header drag / close button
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
        [self postClickRight:NO];
    } else if (NSPointInRect(p, _rightBtnRect)) {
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
@end

@implementation BaldurTrackpadOverlayController {
    NSPanel *_panel;
    NSVisualEffectView *_glass;
    BaldurTrackpadSurfaceView *_padView;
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
    CGFloat w = MIN(360.0, vf.size.width - 28.0);
    CGFloat h = MIN(250.0, vf.size.height * 0.34);
    CGFloat x = round(NSMaxX(vf) - w - 18.0);
    CGFloat y = round(vf.origin.y + 84.0);
    [_panel setFrame:NSMakeRect(x, y, w, h) display:YES];
}

- (void)show {
    if (!_panel) {
        NSVisualEffectView *g = nil;
        _panel = baldurMakeGlassPanel(NSMakeRect(0, 0, 340, 236), 20.0, NO, &g);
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
}

- (void)hide {
    if (!_panel) return;
    _glass.state = NSVisualEffectStateInactive;
    [_panel orderOut:nil];
    _padView = nil;
    _glass = nil;
    _panel = nil; // Destroyed cleanly when not in Virtual Trackpad mode -> 0% idle CPU
}
@end
