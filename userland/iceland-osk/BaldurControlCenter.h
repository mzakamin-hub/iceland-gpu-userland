// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurControlCenter.h: OPPO Pad Mini-inspired Liquid Glass Control Center popover panel
// for Lenovo Legion Tab Y700 5th Gen (TB-323FU / baldur) running macOS 27.3.
//
// Performance contract:
//   - Lazily created ONLY when the user taps the menu bar icon.
//   - Immediately torn down (all NSVisualEffectViews deactivated, momentum timer stopped,
//     panel set to nil, all global/local monitors removed) when closed -> 0.0% idle CPU.
//   - Compact 624pt vertical layout fits standard portrait & landscape scales without clipping,
//     AND embeds a dedicated dual-input scroll container supporting BOTH mouse scroll wheel /
//     trackpad scroll AND 1:1 direct single-finger touch drag (plus momentum coast & Up/Down/PgUp/PgDn).
#pragma once

#import "BaldurGlassCommon.h"

// Immutable snapshot of all Control Center state rendered by the Liquid Glass popover
@interface BaldurControlCenterState : NSObject
@property (nonatomic, assign) BOOL trackpadMode;
@property (nonatomic, assign) BOOL oskVisible;
@property (nonatomic, assign) BOOL oskDocked;
@property (nonatomic, assign) BaldurOskLayoutMode oskLayoutMode;
@property (nonatomic, assign) BaldurGlassStyle glassStyle;
@property (nonatomic, assign) BOOL autoPopupEnabled;
@property (nonatomic, assign) BOOL hideOskOnExternalKbd;
@property (nonatomic, assign) BOOL externalKbdConnected;
@property (nonatomic, copy) NSString *externalKbdName;

@property (nonatomic, assign) BOOL unlockEnabled;
@property (nonatomic, assign) BOOL unlockConfigured;
@property (nonatomic, copy) NSString *unlockSubtitle;

@property (nonatomic, assign) double trackingSpeed;      // 0.40 .. 2.20
@property (nonatomic, assign) double scrollSpeed;        // 0.30 .. 2.00
@property (nonatomic, assign) BOOL naturalScroll;
@property (nonatomic, assign) BOOL tapToClick;
@property (nonatomic, assign) BOOL twoFingerRightClick;
@property (nonatomic, assign) BOOL tapDrag;

@property (nonatomic, assign) BOOL rotationLocked;
@property (nonatomic, assign) int currentRotDeg;
@property (nonatomic, assign) BOOL dynamicVolumeKeys;
@property (nonatomic, assign) BOOL rotationFadeAnim;

@property (nonatomic, assign) int currentRefreshHz;
@property (nonatomic, copy) NSArray<NSNumber *> *supportedRefreshRates;
@property (nonatomic, assign) int currentScalePct;
@end

@implementation BaldurControlCenterState
@end

@interface BaldurFlippedHostView : NSView
@end
@implementation BaldurFlippedHostView
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
@end

@protocol BaldurControlCenterDelegate <NSObject>
- (void)ccSelectDirectTouch:(BOOL)directTouch;
- (void)ccToggleKeyboardManual;
- (void)ccToggleKeyboardDockMode;
- (void)ccSelectOskLayoutMode:(BaldurOskLayoutMode)mode;
- (void)ccSelectGlassStyle:(BaldurGlassStyle)style;
- (void)ccToggleAutoPopup;
- (void)ccToggleHideOskOnExternalKbd;
- (void)ccToggleUnlockEnabled;
- (void)ccTriggerLockNow;
- (void)ccOpenUnlockSetup;
- (void)ccSetTrackingSpeed:(double)speed;
- (void)ccSetScrollSpeed:(double)speed;
- (void)ccToggleNaturalScroll;
- (void)ccToggleTapToClick;
- (void)ccToggleTwoFingerRightClick;
- (void)ccToggleTapDrag;
- (void)ccSetRotationLocked:(BOOL)locked;
- (void)ccRotateToDeg:(int)deg;
- (void)ccToggleDynamicVolumeKeys;
- (void)ccToggleRotationFadeAnim;
- (void)ccSelectRefreshRateHz:(int)hz;
- (void)ccSelectScalePercent:(int)pct;
- (void)ccRequestRestartToAndroid;
@end

@class BaldurCCInteractiveView;
@class BaldurCCScrollContainerView;

// Non-intercepting overlay vertical scrollbar thumb drawn only when panelH < contentH
@interface BaldurCCScrollIndicatorView : NSView
@property (nonatomic, assign) double scrollY;
@property (nonatomic, assign) double contentHeight;
@property (nonatomic, assign) double viewportHeight;
@property (nonatomic, assign) BOOL scrollingActive;
@end

@implementation BaldurCCScrollIndicatorView
- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (NSView *)hitTest:(NSPoint)point { (void)point; return nil; }

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    CGFloat insetY = 10.0;
    CGFloat trackH = self.bounds.size.height - insetY * 2.0;
    double thumbY = 0.0, thumbH = 0.0;
    if (!baldur_cc_scrollbar_thumb(_scrollY, _contentHeight, _viewportHeight, trackH, 28.0, &thumbY, &thumbH)) {
        return;
    }
    CGFloat w = _scrollingActive ? 4.0 : 3.0;
    NSRect r = NSMakeRect(self.bounds.size.width - w - 2.0,
                          round(insetY + thumbY),
                          w,
                          round(thumbH));
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:r xRadius:w * 0.5 yRadius:w * 0.5];
    [[NSColor colorWithWhite:1.0 alpha:(_scrollingActive ? 0.62 : 0.34)] setFill];
    [p fill];
}
@end

// Direct-Touch gesture recognizer attached to the stationary scroll container so finger
// coordinates never drift while the inner document host scrolls underneath.
@interface BaldurCCTouchGR : NSGestureRecognizer
@property (nonatomic, weak) BaldurCCScrollContainerView *container;
- (instancetype)initWithContainer:(BaldurCCScrollContainerView *)c;
@end

typedef enum {
    kCCActNone = 0,
    kCCActDirectTouch,
    kCCActVirtualTrackpad,
    kCCActToggleOsk,
    kCCActToggleDock,
    kCCActToggleAutoPopup,
    kCCActOskLayout,
    kCCActGlassStyle,
    kCCActUnlockRow,
    kCCActUnlockLockNow,
    kCCActUnlockSetup,
    kCCActSliderTrack,
    kCCActSliderScroll,
    kCCActNaturalScroll,
    kCCActTapToClick,
    kCCActTwoFingerRight,
    kCCActTapDrag,
    kCCActAutoRotate,
    kCCActLockRotate,
    kCCActRot0,
    kCCActRot90,
    kCCActRot180,
    kCCActRot270,
    kCCActDynamicVol,
    kCCActRotFade,
    kCCActExtKbdHide,
    kCCActRefreshRate,
    kCCActScalePct,
    kCCActLockNowBottom,
    kCCActRestartAndroid,
} BaldurCCActionId;

typedef struct {
    NSRect rect;
    BaldurCCActionId action;
    int param;
} BaldurCCHitZone;

@interface BaldurCCInteractiveView : NSView
@property (nonatomic, strong) BaldurControlCenterState *state;
@property (nonatomic, weak) id<BaldurControlCenterDelegate> delegate;
@property (nonatomic, weak) BaldurCCScrollContainerView *scrollContainer;
- (void)rebuildCardBackdrops:(NSMutableArray<NSView *> *)cards inHost:(NSView *)host;
- (void)handleTouchEvent:(NSEvent *)event phase:(NSTouchPhase)phase inContainer:(BaldurCCScrollContainerView *)container;
- (BOOL)hasActiveTouch;
+ (CGFloat)preferredWidth;
+ (CGFloat)preferredHeight;
@end

// Dedicated clipped scroll container supporting mouse wheel, trackpad scroll, direct-touch
// single-finger pan + inertia coast, mouse drag pan, and keyboard Up/Down/PgUp/PgDn.
@interface BaldurCCScrollContainerView : NSView
@property (nonatomic, strong) BaldurFlippedHostView *docHost;
@property (nonatomic, weak) BaldurCCInteractiveView *ccView;
@property (nonatomic, readonly) double scrollY;
@property (nonatomic, readonly) double maxScrollY;
@property (nonatomic, readonly) BOOL isScrollable;
- (instancetype)initWithViewportFrame:(NSRect)frame contentHeight:(CGFloat)contentH;
- (void)setScrollY:(double)y active:(BOOL)active;
- (void)handleScrollWheel:(NSEvent *)event;
- (void)scrollByPoints:(double)deltaY;
- (void)startMomentumWithVelocity:(double)velPtPerSec;
- (void)stopMomentum;
@end

@implementation BaldurCCTouchGR
- (instancetype)initWithContainer:(BaldurCCScrollContainerView *)c {
    self = [super initWithTarget:nil action:nil];
    if (self) {
        _container = c;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.delaysPrimaryMouseButtonEvents = NO;
    }
    return self;
}
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [self.container.ccView handleTouchEvent:event phase:NSTouchPhaseBegan inContainer:self.container];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
}
- (void)touchesMovedWithEvent:(NSEvent *)event {
    [self.container.ccView handleTouchEvent:event phase:NSTouchPhaseMoved inContainer:self.container];
    if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) {
        self.state = NSGestureRecognizerStateChanged;
    }
}
- (void)touchesEndedWithEvent:(NSEvent *)event {
    [self.container.ccView handleTouchEvent:event phase:NSTouchPhaseEnded inContainer:self.container];
    if (![self.container.ccView hasActiveTouch]) self.state = NSGestureRecognizerStateEnded;
}
- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self.container.ccView handleTouchEvent:event phase:NSTouchPhaseCancelled inContainer:self.container];
    if (![self.container.ccView hasActiveTouch]) self.state = NSGestureRecognizerStateCancelled;
}
@end

@implementation BaldurCCScrollContainerView {
    double _scrollY;
    double _contentHeight;
    BaldurCCScrollIndicatorView *_indicator;
    NSTimer *_momentumTimer;
    NSTimer *_indicatorFadeTimer;
    double _momentumVel;
}

- (instancetype)initWithViewportFrame:(NSRect)frame contentHeight:(CGFloat)contentH {
    self = [super initWithFrame:frame];
    if (self) {
        _contentHeight = contentH;
        _scrollY = 0.0;
        self.wantsLayer = YES;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.layer.masksToBounds = YES;
        if (contentH > frame.size.height + 0.5) {
            self.layer.cornerRadius = 20.0;
            self.layer.cornerCurve = kCACornerCurveContinuous;
        }
        self.allowedTouchTypes = NSTouchTypeMaskDirect;

        _docHost = [[BaldurFlippedHostView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, contentH)];
        _docHost.wantsLayer = YES;
        _docHost.layer.backgroundColor = [NSColor clearColor].CGColor;
        [self addSubview:_docHost];

        _indicator = [[BaldurCCScrollIndicatorView alloc] initWithFrame:NSMakeRect(0, 0, frame.size.width, frame.size.height)];
        _indicator.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        _indicator.contentHeight = contentH;
        _indicator.viewportHeight = frame.size.height;
        _indicator.scrollY = 0.0;
        [self addSubview:_indicator positioned:NSWindowAbove relativeTo:_docHost];

        [self addGestureRecognizer:[[BaldurCCTouchGR alloc] initWithContainer:self]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (double)scrollY { return _scrollY; }
- (double)maxScrollY { return MAX(0.0, _contentHeight - self.bounds.size.height); }
- (BOOL)isScrollable { return self.maxScrollY > 0.5; }

- (void)scheduleIndicatorIdle {
    [_indicatorFadeTimer invalidate];
    __weak typeof(self) weakSelf = self;
    _indicatorFadeTimer = [NSTimer scheduledTimerWithTimeInterval:0.65 repeats:NO block:^(NSTimer *t) {
        (void)t;
        BaldurCCScrollContainerView *s = weakSelf;
        if (!s) return;
        s->_indicator.scrollingActive = NO;
        [s->_indicator setNeedsDisplay:YES];
    }];
}

- (void)setScrollY:(double)y active:(BOOL)active {
    double clamped = baldur_cc_clamp_scroll(y, _contentHeight, self.bounds.size.height);
    BOOL changed = (fabs(clamped - _scrollY) > 0.05);
    _scrollY = clamped;
    if (changed) {
        NSRect df = _docHost.frame;
        df.origin.y = -round(_scrollY);
        _docHost.frame = df;
    }
    _indicator.scrollY = _scrollY;
    _indicator.viewportHeight = self.bounds.size.height;
    _indicator.contentHeight = _contentHeight;
    if (active) {
        _indicator.scrollingActive = YES;
        [self scheduleIndicatorIdle];
    }
    [_indicator setNeedsDisplay:YES];
}

- (void)stopMomentum {
    [_momentumTimer invalidate];
    _momentumTimer = nil;
    _momentumVel = 0.0;
    [_indicatorFadeTimer invalidate];
    _indicatorFadeTimer = nil;
}

- (void)startMomentumWithVelocity:(double)velPtPerSec {
    [self stopMomentum];
    if (!self.isScrollable || fabs(velPtPerSec) < 60.0) return;
    _momentumVel = MAX(-2800.0, MIN(2800.0, velPtPerSec));
    __weak typeof(self) weakSelf = self;
    _momentumTimer = [NSTimer scheduledTimerWithTimeInterval:(1.0 / 60.0) repeats:YES block:^(NSTimer *t) {
        BaldurCCScrollContainerView *s = weakSelf;
        if (!s) { [t invalidate]; return; }
        double step = s->_momentumVel * (1.0 / 60.0);
        double nextY = baldur_cc_clamp_scroll(s->_scrollY + step, s->_contentHeight, s.bounds.size.height);
        BOOL hitBound = (fabs(nextY - (s->_scrollY + step)) > 0.25);
        [s setScrollY:nextY active:YES];
        s->_momentumVel *= 0.88;
        if (hitBound || fabs(s->_momentumVel) < 18.0) {
            [t invalidate];
            s->_momentumTimer = nil;
            s->_momentumVel = 0.0;
        }
    }];
}

- (void)handleScrollWheel:(NSEvent *)event {
    if (!event || !self.isScrollable) return;
    [self stopMomentum];
    double nextY = baldur_cc_apply_scroll_wheel(_scrollY, _contentHeight, self.bounds.size.height,
                                                event.scrollingDeltaY, event.deltaY,
                                                event.hasPreciseScrollingDeltas ? true : false);
    [self setScrollY:nextY active:YES];
}

- (void)scrollByPoints:(double)deltaY {
    if (!self.isScrollable) return;
    [self stopMomentum];
    [self setScrollY:(_scrollY + deltaY) active:YES];
}

- (void)scrollWheel:(NSEvent *)event {
    [self handleScrollWheel:event];
}
@end

@implementation BaldurCCInteractiveView {
    BaldurCCHitZone _zones[64];
    int _zoneCount;
    NSRect _cardRects[18];
    CGFloat _cardRadii[18];
    int _cardCount;
    NSRect _trackSliderBar;
    NSRect _scrollSliderBar;
    int _draggingSlider; // 0=none, 1=track, 2=scroll
    int _pressedZone;
    BaldurPanMode _panMode;
    NSPoint _startContainerPt;
    NSPoint _lastContainerPt;
    double _startScrollY;
    NSTimeInterval _lastMoveTime;
    double _scrollVelY;
    id _activeTouchId;
    NSTimeInterval _lastDirectTouchTime;
}

+ (CGFloat)preferredWidth { return 344.0; }
+ (CGFloat)preferredHeight { return 708.0; }

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _pressedZone = -1;
        _panMode = kBaldurPanUndecided;
        self.wantsLayer = YES;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (BOOL)hasActiveTouch { return _activeTouchId != nil; }

- (void)scrollWheel:(NSEvent *)event {
    [self.scrollContainer handleScrollWheel:event];
}

- (void)addCard:(NSRect)r radius:(CGFloat)rad {
    if (_cardCount < 18) {
        _cardRects[_cardCount] = r;
        _cardRadii[_cardCount] = rad;
        _cardCount++;
    }
}

- (void)addZone:(NSRect)r action:(BaldurCCActionId)act param:(int)param {
    if (_zoneCount < 64) {
        _zones[_zoneCount++] = (BaldurCCHitZone){ r, act, param };
    }
}

- (void)computeLayout {
    _zoneCount = 0;
    _cardCount = 0;
    CGFloat w = self.bounds.size.width;
    CGFloat pad = 8.0;
    CGFloat gap = 6.0;
    CGFloat cw = w - pad * 2.0;
    CGFloat halfW = (cw - gap) * 0.5;
    CGFloat y = 6.0;

    // 1. Row 1: Direct Touch | Virtual Trackpad (y=6..52)
    NSRect rDirect = NSMakeRect(pad, y, halfW, 46.0);
    NSRect rTrack  = NSMakeRect(pad + halfW + gap, y, halfW, 46.0);
    [self addCard:rDirect radius:20.0];
    [self addCard:rTrack  radius:20.0];
    [self addZone:rDirect action:kCCActDirectTouch param:0];
    [self addZone:rTrack  action:kCCActVirtualTrackpad param:0];
    y += 46.0 + gap;

    // 2. Row 2: Virtual Keyboard full-width pill (y=58..104)
    NSRect rOsk = NSMakeRect(pad, y, cw, 46.0);
    [self addCard:rOsk radius:20.0];
    NSRect rOskAuto = NSMakeRect(NSMaxX(rOsk) - 42.0, y + 9.0, 34.0, 28.0);
    NSRect rOskDock = NSMakeRect(rOskAuto.origin.x - 39.0, y + 9.0, 34.0, 28.0);
    [self addZone:rOskAuto action:kCCActToggleAutoPopup param:0];
    [self addZone:rOskDock action:kCCActToggleDock param:0];
    [self addZone:rOsk     action:kCCActToggleOsk param:0];
    y += 46.0 + gap;

    // 2b. Keyboard Layout (Full | Tablet | Phone | Split) + Glass Style (Liquid | Clear | Dark)
    NSRect rLayoutCard = NSMakeRect(pad, y, cw, 78.0);
    [self addCard:rLayoutCard radius:18.0];
    CGFloat lSegW = (cw - 24.0 - 18.0) / 4.0;
    const int layOrder[4] = {
        kBaldurOskLayoutFullQwerty, kBaldurOskLayoutTablet,
        kBaldurOskLayoutPhone, kBaldurOskLayoutSplit
    };
    for (int i = 0; i < 4; ++i) {
        [self addZone:NSMakeRect(pad + 12.0 + i * (lSegW + 6.0), y + 21.0, lSegW, 24.0)
               action:kCCActOskLayout param:layOrder[i]];
    }
    CGFloat gSegW = (cw - 24.0 - 12.0) / 3.0;
    for (int i = 0; i < 3; ++i) {
        [self addZone:NSMakeRect(pad + 12.0 + i * (gSegW + 6.0), y + 49.0, gSegW, 23.0)
               action:kCCActGlassStyle param:i];
    }
    y += 78.0 + gap;

    // 3. Row 3: Touch Unlock full-width pill
    NSRect rUnlock = NSMakeRect(pad, y, cw, 46.0);
    [self addCard:rUnlock radius:20.0];
    NSRect rUnlSetup = NSMakeRect(NSMaxX(rUnlock) - 36.0, y + 9.0, 28.0, 28.0);
    NSRect rUnlLock  = NSMakeRect(rUnlSetup.origin.x - 37.0, y + 9.0, 32.0, 28.0);
    [self addZone:rUnlSetup action:kCCActUnlockSetup param:0];
    [self addZone:rUnlLock  action:kCCActUnlockLockNow param:0];
    [self addZone:rUnlock   action:kCCActUnlockRow param:0];
    y += 46.0 + gap;

    // 4. Row 4: Sliders card (Tracking Speed + Scroll Speed, y=162..240)
    NSRect rSliders = NSMakeRect(pad, y, cw, 78.0);
    [self addCard:rSliders radius:18.0];
    _trackSliderBar  = NSMakeRect(pad + 34.0, y + 20.0, cw - 68.0, 14.0);
    _scrollSliderBar = NSMakeRect(pad + 34.0, y + 59.0, cw - 68.0, 14.0);
    [self addZone:NSMakeRect(pad + 12.0, y + 12.0, cw - 24.0, 26.0) action:kCCActSliderTrack param:0];
    [self addZone:NSMakeRect(pad + 12.0, y + 51.0, cw - 24.0, 26.0) action:kCCActSliderScroll param:0];
    y += 78.0 + gap;

    // 5. Row 5: 2x2 Gesture toggles (y=246..320)
    CGFloat gH = 34.0;
    NSRect rNat   = NSMakeRect(pad, y, halfW, gH);
    NSRect rTap   = NSMakeRect(pad + halfW + gap, y, halfW, gH);
    NSRect rRight = NSMakeRect(pad, y + gH + 6.0, halfW, gH);
    NSRect rDrag  = NSMakeRect(pad + halfW + gap, y + gH + 6.0, halfW, gH);
    [self addCard:rNat   radius:16.0];
    [self addCard:rTap   radius:16.0];
    [self addCard:rRight radius:16.0];
    [self addCard:rDrag  radius:16.0];
    [self addZone:rNat   action:kCCActNaturalScroll param:0];
    [self addZone:rTap   action:kCCActTapToClick param:0];
    [self addZone:rRight action:kCCActTwoFingerRight param:0];
    [self addZone:rDrag  action:kCCActTapDrag param:0];
    y += gH * 2.0 + 6.0 + gap;

    // 6. Row 6: Auto-Rotate | Orientation Lock (y=326..364)
    NSRect rAutoR = NSMakeRect(pad, y, halfW, 38.0);
    NSRect rLockR = NSMakeRect(pad + halfW + gap, y, halfW, 38.0);
    [self addCard:rAutoR radius:18.0];
    [self addCard:rLockR radius:18.0];
    [self addZone:rAutoR action:kCCActAutoRotate param:0];
    [self addZone:rLockR action:kCCActLockRotate param:0];
    y += 38.0 + gap;

    // 7. Row 7: Rotation 0/90/180/270 + Dynamic Vol + Fade Anim + Ext Kbd Hide (y=370..494)
    NSRect rRotCard = NSMakeRect(pad, y, cw, 124.0);
    [self addCard:rRotCard radius:18.0];
    CGFloat segW = (cw - 24.0 - 18.0) / 4.0;
    const BaldurCCActionId rotActs[4] = { kCCActRot0, kCCActRot90, kCCActRot180, kCCActRot270 };
    const int rotVals[4] = { 0, 90, 180, 270 };
    for (int i = 0; i < 4; ++i) {
        [self addZone:NSMakeRect(pad + 12.0 + i * (segW + 6.0), y + 24.0, segW, 30.0)
               action:rotActs[i] param:rotVals[i]];
    }
    [self addZone:NSMakeRect(pad + 8.0, y + 58.0,  cw - 16.0, 21.0) action:kCCActDynamicVol param:0];
    [self addZone:NSMakeRect(pad + 8.0, y + 80.0,  cw - 16.0, 21.0) action:kCCActRotFade param:0];
    [self addZone:NSMakeRect(pad + 8.0, y + 102.0, cw - 16.0, 21.0) action:kCCActExtKbdHide param:0];
    y += 124.0 + gap;

    // 8. Row 8: Display Refresh Rate + HiDPI Scale (y=500..576)
    NSRect rDisp = NSMakeRect(pad, y, cw, 76.0);
    [self addCard:rDisp radius:18.0];
    NSArray<NSNumber *> *rates = _state.supportedRefreshRates.count ? _state.supportedRefreshRates : @[ @(60), @(90), @(120), @(144) ];
    int rCnt = (int)MIN(rates.count, (NSUInteger)5);
    CGFloat rPillW = (cw - 24.0 - 6.0 * (rCnt - 1)) / (CGFloat)MAX(1, rCnt);
    for (int i = 0; i < rCnt; ++i) {
        [self addZone:NSMakeRect(pad + 12.0 + i * (rPillW + 6.0), y + 22.0, rPillW, 23.0)
               action:kCCActRefreshRate param:rates[(NSUInteger)i].intValue];
    }
    const int scales[5] = { 100, 150, 175, 200, 250 };
    CGFloat sPillW = (cw - 24.0 - 6.0 * 4.0) / 5.0;
    for (int i = 0; i < 5; ++i) {
        [self addZone:NSMakeRect(pad + 12.0 + i * (sPillW + 6.0), y + 49.0, sPillW, 23.0)
               action:kCCActScalePct param:scales[i]];
    }
    y += 76.0 + gap;

    // 9. Row 9: Lock Now | Restart to Android (y=582..618, bottom pad=6 -> total 624pt)
    NSRect rLockNow = NSMakeRect(pad, y, halfW, 36.0);
    NSRect rReboot  = NSMakeRect(pad + halfW + gap, y, halfW, 36.0);
    [self addCard:rLockNow radius:18.0];
    [self addCard:rReboot  radius:18.0];
    [self addZone:rLockNow action:kCCActLockNowBottom param:0];
    [self addZone:rReboot  action:kCCActRestartAndroid param:0];
}

- (void)rebuildCardBackdrops:(NSMutableArray<NSView *> *)cards inHost:(NSView *)host {
    [self computeLayout];
    BaldurGlassStyle gst = _state ? baldur_osk_normalize_glass_style((int)_state.glassStyle) : kBaldurGlassLiquid;
    for (NSView *v in cards) {
        baldurSetGlassActive(v, NO);
        [v removeFromSuperview];
    }
    [cards removeAllObjects];
    for (int i = 0; i < _cardCount; ++i) {
        NSView *v = baldurMakeGlassBackdropView(_cardRects[i], _cardRadii[i], gst);
        baldurSetGlassActive(v, YES);
        [host addSubview:v positioned:NSWindowBelow relativeTo:self];
        [cards addObject:v];
    }
}

// Drawing helpers
- (void)drawCircleIcon:(NSPoint)center radius:(CGFloat)r active:(BOOL)active symbol:(NSString *)sym pt:(CGFloat)pt {
    NSRect cr = NSMakeRect(center.x - r, center.y - r, r * 2.0, r * 2.0);
    NSBezierPath *cp = [NSBezierPath bezierPathWithOvalInRect:cr];
    [(active ? baldurAccentBlue() : [NSColor colorWithWhite:1.0 alpha:0.14]) setFill];
    [cp fill];
    NSImage *img = baldurSymbolImage(sym, pt, NSFontWeightMedium,
                                     active ? [NSColor whiteColor] : [NSColor colorWithWhite:1.0 alpha:0.86]);
    if (img) {
        [img drawInRect:NSMakeRect(round(center.x - img.size.width * 0.5),
                                   round(center.y - img.size.height * 0.5),
                                   img.size.width, img.size.height)
               fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }
}

- (void)drawModeTile:(NSRect)r active:(BOOL)active symbol:(NSString *)sym title:(NSString *)title sub:(NSString *)sub {
    baldurDrawGlassCardEx(r, 20.0, _state ? _state.glassStyle : kBaldurGlassLiquid, active);
    [self drawCircleIcon:NSMakePoint(r.origin.x + 23.0, NSMidY(r)) radius:14.5 active:active symbol:sym pt:13.0];
    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: [NSColor whiteColor],
    };
    NSDictionary *sa = @{
        NSFontAttributeName: [NSFont systemFontOfSize:10.0 weight:NSFontWeightRegular],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.68],
    };
    [title drawAtPoint:NSMakePoint(r.origin.x + 44.0, r.origin.y + 8.0) withAttributes:ta];
    [sub drawAtPoint:NSMakePoint(r.origin.x + 44.0, r.origin.y + 25.0) withAttributes:sa];
}

- (void)drawCompactTogglePill:(NSRect)r radius:(CGFloat)rad active:(BOOL)active symbol:(NSString *)sym title:(NSString *)title {
    baldurDrawGlassCardEx(r, rad, _state ? _state.glassStyle : kBaldurGlassLiquid, active);
    [self drawCircleIcon:NSMakePoint(r.origin.x + 19.0, NSMidY(r)) radius:11.0 active:active symbol:sym pt:10.5];
    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:(active ? 0.98 : 0.80)],
    };
    NSSize sz = [title sizeWithAttributes:ta];
    [title drawAtPoint:NSMakePoint(r.origin.x + 36.0, round(NSMidY(r) - sz.height * 0.5)) withAttributes:ta];
}

- (void)drawSliderRowTitle:(NSString *)title rightVal:(NSString *)val leftSym:(NSString *)ls rightSym:(NSString *)rs
                     barRect:(NSRect)bar fraction:(double)frac topY:(CGFloat)topY cardX:(CGFloat)cx cardW:(CGFloat)cw {
    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.88],
    };
    NSDictionary *va = @{
        NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.68],
    };
    [title drawAtPoint:NSMakePoint(cx + 14.0, topY) withAttributes:ta];
    NSSize vsz = [val sizeWithAttributes:va];
    [val drawAtPoint:NSMakePoint(cx + cw - 14.0 - vsz.width, topY) withAttributes:va];

    NSImage *lImg = baldurSymbolImage(ls, 11.0, NSFontWeightMedium, [NSColor colorWithWhite:1.0 alpha:0.68]);
    if (lImg) {
        [lImg drawInRect:NSMakeRect(cx + 13.0, round(NSMidY(bar) - lImg.size.height * 0.5), lImg.size.width, lImg.size.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }
    NSImage *rImg = baldurSymbolImage(rs, 11.0, NSFontWeightMedium, [NSColor colorWithWhite:1.0 alpha:0.68]);
    if (rImg) {
        [rImg drawInRect:NSMakeRect(cx + cw - 13.0 - rImg.size.width, round(NSMidY(bar) - rImg.size.height * 0.5), rImg.size.width, rImg.size.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    NSRect trackR = NSMakeRect(bar.origin.x, NSMidY(bar) - 2.5, bar.size.width, 5.0);
    NSBezierPath *tp = [NSBezierPath bezierPathWithRoundedRect:trackR xRadius:2.5 yRadius:2.5];
    [[NSColor colorWithWhite:1.0 alpha:0.20] setFill];
    [tp fill];

    double clamped = MAX(0.0, MIN(1.0, frac));
    CGFloat fillW = MAX(5.0, trackR.size.width * clamped);
    NSBezierPath *fp = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(trackR.origin.x, trackR.origin.y, fillW, 5.0)
                                                       xRadius:2.5 yRadius:2.5];
    [baldurAccentBlue() setFill];
    [fp fill];

    CGFloat knobX = trackR.origin.x + trackR.size.width * clamped;
    NSRect knobR = NSMakeRect(knobX - 7.0, NSMidY(bar) - 7.0, 14.0, 14.0);
    NSBezierPath *kp = [NSBezierPath bezierPathWithOvalInRect:knobR];
    [[NSColor whiteColor] setFill];
    [kp fill];
}

- (void)drawIosSwitchRow:(NSRect)rowRect title:(NSString *)title on:(BOOL)on {
    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.88],
    };
    NSSize tsz = [title sizeWithAttributes:ta];
    [title drawAtPoint:NSMakePoint(rowRect.origin.x + 4.0, round(NSMidY(rowRect) - tsz.height * 0.5)) withAttributes:ta];

    CGFloat swW = 32.0, swH = 18.0;
    NSRect sr = NSMakeRect(NSMaxX(rowRect) - swW - 4.0, round(NSMidY(rowRect) - swH * 0.5), swW, swH);
    NSBezierPath *sp = [NSBezierPath bezierPathWithRoundedRect:sr xRadius:swH * 0.5 yRadius:swH * 0.5];
    [(on ? baldurAccentBlue() : [NSColor colorWithWhite:1.0 alpha:0.22]) setFill];
    [sp fill];

    CGFloat knobD = 14.0;
    CGFloat kx = on ? (NSMaxX(sr) - knobD - 2.0) : (sr.origin.x + 2.0);
    NSBezierPath *kp = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(kx, sr.origin.y + 2.0, knobD, knobD)];
    [[NSColor whiteColor] setFill];
    [kp fill];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self computeLayout];
    BaldurControlCenterState *st = _state;
    if (!st) return;

    CGFloat w = self.bounds.size.width;
    CGFloat pad = 8.0, gap = 6.0, cw = w - pad * 2.0, halfW = (cw - gap) * 0.5;
    CGFloat y = 6.0;

    // Row 1: Direct Touch | Virtual Trackpad
    [self drawModeTile:NSMakeRect(pad, y, halfW, 46.0) active:!st.trackpadMode
                symbol:@"hand.point.up.left.fill" title:@"Direct Touch"
                   sub:(!st.trackpadMode ? @"Active · Native Multi-Touch" : @"Tap to Switch")];
    [self drawModeTile:NSMakeRect(pad + halfW + gap, y, halfW, 46.0) active:st.trackpadMode
                symbol:@"rectangle.and.hand.point.up.left.filled" title:@"Virtual Trackpad"
                   sub:(st.trackpadMode ? @"Active · Pointer" : @"Pointer & Scroll")];
    y += 46.0 + gap;

    // Row 2: Virtual Keyboard
    NSRect rOsk = NSMakeRect(pad, y, cw, 46.0);
    baldurDrawGlassCardEx(rOsk, 20.0, st.glassStyle, st.oskVisible);
    [self drawCircleIcon:NSMakePoint(rOsk.origin.x + 23.0, NSMidY(rOsk)) radius:14.5
                  active:st.oskVisible symbol:@"keyboard" pt:13.0];
    NSDictionary *tAttr = @{ NSFontAttributeName: [NSFont systemFontOfSize:12.5 weight:NSFontWeightSemibold],
                             NSForegroundColorAttributeName: [NSColor whiteColor] };
    NSDictionary *sAttr = @{ NSFontAttributeName: [NSFont systemFontOfSize:10.0 weight:NSFontWeightRegular],
                             NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.68] };
    [@"On-Screen Keyboard" drawAtPoint:NSMakePoint(rOsk.origin.x + 44.0, y + 8.0) withAttributes:tAttr];
    NSString *oskSub = nil;
    if (st.externalKbdConnected && st.hideOskOnExternalKbd && !st.oskVisible) {
        oskSub = @"Ext. Keyboard Connected · Tap to Show";
    } else if (st.oskVisible) {
        oskSub = st.oskDocked ? @"Shown · Docked Bottom" : @"Shown · Floating Mini";
    } else {
        oskSub = st.autoPopupEnabled ? @"Tap to Show · Auto-Popup" : @"Tap to Show · Manual";
    }
    [oskSub drawAtPoint:NSMakePoint(rOsk.origin.x + 44.0, y + 25.0) withAttributes:sAttr];

    NSRect rOskAuto = NSMakeRect(NSMaxX(rOsk) - 42.0, y + 9.0, 34.0, 28.0);
    NSRect rOskDock = NSMakeRect(rOskAuto.origin.x - 39.0, y + 9.0, 34.0, 28.0);
    for (int i = 0; i < 2; ++i) {
        NSRect mr = (i == 0) ? rOskDock : rOskAuto;
        BOOL on = (i == 0) ? st.oskDocked : st.autoPopupEnabled;
        NSString *sym = (i == 0) ? (st.oskDocked ? @"rectangle.bottomthird.inset.filled" : @"pip") : @"text.cursor";
        NSBezierPath *mp = [NSBezierPath bezierPathWithRoundedRect:mr xRadius:10.0 yRadius:10.0];
        [(on ? [baldurAccentBlue() colorWithAlphaComponent:0.82] : [NSColor colorWithWhite:1.0 alpha:0.12]) setFill];
        [mp fill];
        NSImage *mi = baldurSymbolImage(sym, 12.0, NSFontWeightMedium, [NSColor whiteColor]);
        if (mi) {
            [mi drawInRect:NSMakeRect(round(NSMidX(mr) - mi.size.width * 0.5), round(NSMidY(mr) - mi.size.height * 0.5),
                                      mi.size.width, mi.size.height)
                  fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
        }
    }
    y += 46.0 + gap;

    // Row 2b: Keyboard Layout & Glass Style card
    NSRect rLayoutCard = NSMakeRect(pad, y, cw, 78.0);
    baldurDrawGlassCardEx(rLayoutCard, 18.0, st.glassStyle, NO);
    NSDictionary *lhAttr = @{ NSFontAttributeName: [NSFont systemFontOfSize:10.0 weight:NSFontWeightSemibold],
                              NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.78] };
    NSDictionary *lrAttr = @{ NSFontAttributeName: [NSFont systemFontOfSize:10.0 weight:NSFontWeightMedium],
                              NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.58] };
    [[NSString stringWithFormat:@"Keyboard Layout · %s", baldur_osk_layout_name(st.oskLayoutMode)]
        drawAtPoint:NSMakePoint(pad + 14.0, y + 5.0) withAttributes:lhAttr];
    NSString *gsRight = [NSString stringWithFormat:@"Glass · %s", baldur_osk_glass_style_name(st.glassStyle)];
    NSSize gsSz = [gsRight sizeWithAttributes:lrAttr];
    [gsRight drawAtPoint:NSMakePoint(pad + cw - 14.0 - gsSz.width, y + 5.0) withAttributes:lrAttr];

    const int layOrder[4] = {
        kBaldurOskLayoutFullQwerty, kBaldurOskLayoutTablet,
        kBaldurOskLayoutPhone, kBaldurOskLayoutSplit
    };
    NSString *layNames[4] = { @"Full", @"Tablet", @"Phone", @"Split" };
    CGFloat lSegW = (cw - 24.0 - 18.0) / 4.0;
    for (int i = 0; i < 4; ++i) {
        NSRect lr = NSMakeRect(pad + 12.0 + i * (lSegW + 6.0), y + 21.0, lSegW, 24.0);
        BOOL sel = ((int)st.oskLayoutMode == layOrder[i]);
        NSBezierPath *lp = [NSBezierPath bezierPathWithRoundedRect:lr xRadius:9.0 yRadius:9.0];
        [(sel ? [baldurAccentBlue() colorWithAlphaComponent:0.86] : [NSColor colorWithWhite:1.0 alpha:0.12]) setFill];
        [lp fill];
        if (sel) {
            [[NSColor colorWithWhite:1.0 alpha:0.35] setStroke];
            lp.lineWidth = 0.7;
            [lp stroke];
        }
        NSDictionary *la = @{ NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:(sel ? NSFontWeightSemibold : NSFontWeightMedium)],
                              NSForegroundColorAttributeName: [NSColor whiteColor] };
        NSSize lsz = [layNames[i] sizeWithAttributes:la];
        [layNames[i] drawAtPoint:NSMakePoint(round(NSMidX(lr) - lsz.width * 0.5), round(NSMidY(lr) - lsz.height * 0.5))
                  withAttributes:la];
    }
    NSString *gNames[3] = { @"Liquid Glass", @"Clear", @"Dark" };
    CGFloat gSegW = (cw - 24.0 - 12.0) / 3.0;
    for (int i = 0; i < 3; ++i) {
        NSRect gr = NSMakeRect(pad + 12.0 + i * (gSegW + 6.0), y + 49.0, gSegW, 23.0);
        BOOL sel = ((int)st.glassStyle == i);
        NSBezierPath *gp = [NSBezierPath bezierPathWithRoundedRect:gr xRadius:9.0 yRadius:9.0];
        [(sel ? [baldurAccentBlue() colorWithAlphaComponent:0.86] : [NSColor colorWithWhite:1.0 alpha:0.12]) setFill];
        [gp fill];
        if (sel) {
            [[NSColor colorWithWhite:1.0 alpha:0.35] setStroke];
            gp.lineWidth = 0.7;
            [gp stroke];
        }
        NSDictionary *ga = @{ NSFontAttributeName: [NSFont systemFontOfSize:10.0 weight:(sel ? NSFontWeightSemibold : NSFontWeightMedium)],
                              NSForegroundColorAttributeName: [NSColor whiteColor] };
        NSSize gsz = [gNames[i] sizeWithAttributes:ga];
        [gNames[i] drawAtPoint:NSMakePoint(round(NSMidX(gr) - gsz.width * 0.5), round(NSMidY(gr) - gsz.height * 0.5))
                withAttributes:ga];
    }
    y += 78.0 + gap;

    // Row 3: Touch Unlock
    NSRect rUnl = NSMakeRect(pad, y, cw, 46.0);
    baldurDrawGlassCardEx(rUnl, 20.0, st.glassStyle, st.unlockEnabled);
    [self drawCircleIcon:NSMakePoint(rUnl.origin.x + 23.0, NSMidY(rUnl)) radius:14.5
                  active:st.unlockEnabled symbol:@"lock.shield.fill" pt:13.0];
    [@"Touch Unlock" drawAtPoint:NSMakePoint(rUnl.origin.x + 44.0, y + 8.0) withAttributes:tAttr];
    [st.unlockSubtitle ?: @"Tap to Set PIN / Pattern" drawAtPoint:NSMakePoint(rUnl.origin.x + 44.0, y + 25.0) withAttributes:sAttr];

    NSRect rUnlSetup = NSMakeRect(NSMaxX(rUnl) - 36.0, y + 9.0, 28.0, 28.0);
    NSRect rUnlLock  = NSMakeRect(rUnlSetup.origin.x - 37.0, y + 9.0, 32.0, 28.0);
    NSBezierPath *lp = [NSBezierPath bezierPathWithRoundedRect:rUnlLock xRadius:10.0 yRadius:10.0];
    [[NSColor colorWithWhite:1.0 alpha:0.13] setFill];
    [lp fill];
    NSImage *lockIc = baldurSymbolImage(@"lock.fill", 12.0, NSFontWeightMedium, [NSColor whiteColor]);
    if (lockIc) {
        [lockIc drawInRect:NSMakeRect(round(NSMidX(rUnlLock) - lockIc.size.width * 0.5),
                                      round(NSMidY(rUnlLock) - lockIc.size.height * 0.5),
                                      lockIc.size.width, lockIc.size.height)
                  fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }
    NSImage *chev = baldurSymbolImage(@"chevron.right", 12.0, NSFontWeightSemibold, [NSColor colorWithWhite:1.0 alpha:0.65]);
    if (chev) {
        [chev drawInRect:NSMakeRect(round(NSMidX(rUnlSetup) - chev.size.width * 0.5),
                                    round(NSMidY(rUnlSetup) - chev.size.height * 0.5),
                                    chev.size.width, chev.size.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }
    y += 46.0 + gap;

    // Row 4: Tracking Speed + Scroll Speed sliders card
    NSRect rSliders = NSMakeRect(pad, y, cw, 78.0);
    baldurDrawGlassCardEx(rSliders, 18.0, st.glassStyle, NO);
    double trkFrac = (st.trackingSpeed - 0.40) / 1.80;
    double scrFrac = (st.scrollSpeed - 0.30) / 1.70;
    NSString *scrLabel = (st.scrollSpeed < 0.75) ? @"Fine" : (st.scrollSpeed > 1.35 ? @"Fast" : @"Medium");
    [self drawSliderRowTitle:@"Tracking Speed" rightVal:[NSString stringWithFormat:@"%.2fx", st.trackingSpeed]
                     leftSym:@"tortoise.fill" rightSym:@"hare.fill"
                     barRect:_trackSliderBar fraction:trkFrac topY:y + 5.0 cardX:pad cardW:cw];
    [[NSColor colorWithWhite:1.0 alpha:0.10] setFill];
    NSRectFillUsingOperation(NSMakeRect(pad + 14.0, y + 39.0, cw - 28.0, 0.75), NSCompositingOperationSourceOver);
    [self drawSliderRowTitle:@"Scroll Speed" rightVal:scrLabel
                     leftSym:@"arrow.up.and.down" rightSym:@"arrow.up.and.down.circle.fill"
                     barRect:_scrollSliderBar fraction:scrFrac topY:y + 44.0 cardX:pad cardW:cw];
    y += 78.0 + gap;

    // Row 5: 2x2 Gesture pills
    CGFloat gH = 34.0;
    [self drawCompactTogglePill:NSMakeRect(pad, y, halfW, gH) radius:16.0 active:st.naturalScroll symbol:@"arrow.up.arrow.down" title:@"Natural Scroll"];
    [self drawCompactTogglePill:NSMakeRect(pad + halfW + gap, y, halfW, gH) radius:16.0 active:st.tapToClick symbol:@"hand.tap.fill" title:@"Tap to Click"];
    [self drawCompactTogglePill:NSMakeRect(pad, y + gH + 6.0, halfW, gH) radius:16.0 active:st.twoFingerRightClick symbol:@"contextualmenu.and.cursorarrow" title:@"2-Finger Right Click"];
    [self drawCompactTogglePill:NSMakeRect(pad + halfW + gap, y + gH + 6.0, halfW, gH) radius:16.0 active:st.tapDrag symbol:@"hand.draw.fill" title:@"Tap & Drag"];
    y += gH * 2.0 + 6.0 + gap;

    // Row 6: Auto-Rotate | Lock Orientation
    [self drawCompactTogglePill:NSMakeRect(pad, y, halfW, 38.0) radius:18.0 active:!st.rotationLocked symbol:@"arrow.triangle.2.circlepath" title:@"Auto-Rotate"];
    [self drawCompactTogglePill:NSMakeRect(pad + halfW + gap, y, halfW, 38.0) radius:18.0 active:st.rotationLocked symbol:@"lock.rotation" title:@"Rotation Lock"];
    y += 38.0 + gap;

    // Row 7: Rotation 0/90/180/270 + Dynamic Volume Keys + Fade Anim + External Kbd Auto-Hide
    NSRect rRot = NSMakeRect(pad, y, cw, 124.0);
    baldurDrawGlassCardEx(rRot, 18.0, st.glassStyle, NO);
    NSDictionary *hAttr = @{ NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightSemibold],
                             NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.90] };
    NSDictionary *rAttr = @{ NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightMedium],
                             NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.65] };
    [@"Screen Rotation" drawAtPoint:NSMakePoint(pad + 14.0, y + 6.0) withAttributes:hAttr];
    NSString *degStr = [NSString stringWithFormat:@"Current %d°", st.currentRotDeg];
    NSSize dsz = [degStr sizeWithAttributes:rAttr];
    [degStr drawAtPoint:NSMakePoint(pad + cw - 14.0 - dsz.width, y + 6.0) withAttributes:rAttr];

    CGFloat segW = (cw - 24.0 - 18.0) / 4.0;
    const int rotVals[4] = { 0, 90, 180, 270 };
    NSArray<NSString *> *rotTitles = @[ @"0° Land", @"90° Port", @"180°", @"270°" ];
    for (int i = 0; i < 4; ++i) {
        NSRect sr = NSMakeRect(pad + 12.0 + i * (segW + 6.0), y + 24.0, segW, 30.0);
        BOOL sel = (st.currentRotDeg == rotVals[i]);
        NSBezierPath *sp = [NSBezierPath bezierPathWithRoundedRect:sr xRadius:10.0 yRadius:10.0];
        [(sel ? baldurAccentBlue() : [NSColor colorWithWhite:1.0 alpha:0.12]) setFill];
        [sp fill];
        NSDictionary *ba = @{
            NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:(sel ? NSFontWeightSemibold : NSFontWeightMedium)],
            NSForegroundColorAttributeName: [NSColor whiteColor],
        };
        NSSize bsz = [rotTitles[(NSUInteger)i] sizeWithAttributes:ba];
        [rotTitles[(NSUInteger)i] drawAtPoint:NSMakePoint(round(NSMidX(sr) - bsz.width * 0.5),
                                                          round(NSMidY(sr) - bsz.height * 0.5))
                               withAttributes:ba];
    }

    [self drawIosSwitchRow:NSMakeRect(pad + 10.0, y + 58.0, cw - 20.0, 21.0)
                     title:@"Dynamic Volume Keys (Rotate)" on:st.dynamicVolumeKeys];
    [self drawIosSwitchRow:NSMakeRect(pad + 10.0, y + 80.0, cw - 20.0, 21.0)
                     title:@"Rotation Fade Animation" on:st.rotationFadeAnim];
    NSString *extTitle = st.externalKbdConnected
        ? @"Auto-Hide OSK (Ext. Kbd) · Connected"
        : @"Auto-Hide OSK (Ext. Kbd)";
    [self drawIosSwitchRow:NSMakeRect(pad + 10.0, y + 102.0, cw - 20.0, 21.0)
                     title:extTitle on:st.hideOskOnExternalKbd];
    y += 124.0 + gap;

    // Row 8: Display Refresh Rate + HiDPI Scale
    NSRect rDisp = NSMakeRect(pad, y, cw, 76.0);
    baldurDrawGlassCardEx(rDisp, 18.0, st.glassStyle, NO);
    NSString *dispTitle = [NSString stringWithFormat:@"Refresh Rate · %d Hz", st.currentRefreshHz];
    [dispTitle drawAtPoint:NSMakePoint(pad + 14.0, y + 5.0) withAttributes:hAttr];
    NSString *scaleRight = [NSString stringWithFormat:@"HiDPI %d%%", st.currentScalePct];
    NSSize scSz = [scaleRight sizeWithAttributes:rAttr];
    [scaleRight drawAtPoint:NSMakePoint(pad + cw - 14.0 - scSz.width, y + 5.0) withAttributes:rAttr];

    NSArray<NSNumber *> *rates = st.supportedRefreshRates.count ? st.supportedRefreshRates : @[ @(60), @(90), @(120), @(144) ];
    int rCnt = (int)MIN(rates.count, (NSUInteger)5);
    CGFloat rPillW = (cw - 24.0 - 6.0 * (rCnt - 1)) / (CGFloat)MAX(1, rCnt);
    for (int i = 0; i < rCnt; ++i) {
        int hz = rates[(NSUInteger)i].intValue;
        NSRect rr = NSMakeRect(pad + 12.0 + i * (rPillW + 6.0), y + 22.0, rPillW, 23.0);
        BOOL sel = (abs(st.currentRefreshHz - hz) <= 2);
        NSBezierPath *rp = [NSBezierPath bezierPathWithRoundedRect:rr xRadius:8.5 yRadius:8.5];
        [(sel ? baldurAccentBlue() : [NSColor colorWithWhite:1.0 alpha:0.12]) setFill];
        [rp fill];
        NSString *lbl = [NSString stringWithFormat:@"%dHz", hz];
        NSDictionary *la = @{ NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:10.5 weight:(sel ? NSFontWeightSemibold : NSFontWeightMedium)],
                              NSForegroundColorAttributeName: [NSColor whiteColor] };
        NSSize lsz = [lbl sizeWithAttributes:la];
        [lbl drawAtPoint:NSMakePoint(round(NSMidX(rr) - lsz.width * 0.5), round(NSMidY(rr) - lsz.height * 0.5)) withAttributes:la];
    }

    const int scales[5] = { 100, 150, 175, 200, 250 };
    CGFloat sPillW = (cw - 24.0 - 6.0 * 4.0) / 5.0;
    for (int i = 0; i < 5; ++i) {
        NSRect sr = NSMakeRect(pad + 12.0 + i * (sPillW + 6.0), y + 49.0, sPillW, 23.0);
        BOOL sel = (st.currentScalePct == scales[i]);
        NSBezierPath *sp = [NSBezierPath bezierPathWithRoundedRect:sr xRadius:8.5 yRadius:8.5];
        [(sel ? baldurAccentBlue() : [NSColor colorWithWhite:1.0 alpha:0.11]) setFill];
        [sp fill];
        NSString *lbl = [NSString stringWithFormat:@"%d%%", scales[i]];
        NSDictionary *la = @{ NSFontAttributeName: [NSFont monospacedDigitSystemFontOfSize:10.5 weight:(sel ? NSFontWeightSemibold : NSFontWeightMedium)],
                              NSForegroundColorAttributeName: [NSColor whiteColor] };
        NSSize lsz = [lbl sizeWithAttributes:la];
        [lbl drawAtPoint:NSMakePoint(round(NSMidX(sr) - lsz.width * 0.5), round(NSMidY(sr) - lsz.height * 0.5)) withAttributes:la];
    }
    y += 76.0 + gap;

    // Row 9: Lock Now | Restart to Android
    NSRect rLockNow = NSMakeRect(pad, y, halfW, 36.0);
    NSRect rReboot  = NSMakeRect(pad + halfW + gap, y, halfW, 36.0);
    baldurDrawGlassCardEx(rLockNow, 18.0, st.glassStyle, NO);
    baldurDrawGlassCardEx(rReboot,  18.0, st.glassStyle, NO);
    NSArray<NSString *> *bSyms = @[ @"lock.fill", @"arrow.triangle.2.circlepath.circle" ];
    NSArray<NSString *> *bLbls = @[ @"Lock Screen", @"Restart" ];
    NSRect bRects[2] = { rLockNow, rReboot };
    for (int i = 0; i < 2; ++i) {
        NSColor *tint = (i == 1) ? [NSColor colorWithSRGBRed:1.0 green:0.68 blue:0.42 alpha:0.96] : [NSColor whiteColor];
        NSImage *img = baldurSymbolImage(bSyms[(NSUInteger)i], 12.0, NSFontWeightMedium, tint);
        NSDictionary *ba = @{ NSFontAttributeName: [NSFont systemFontOfSize:11.5 weight:NSFontWeightMedium],
                              NSForegroundColorAttributeName: tint };
        NSSize bsz = [bLbls[(NSUInteger)i] sizeWithAttributes:ba];
        CGFloat tot = (img ? img.size.width + 6.0 : 0.0) + bsz.width;
        CGFloat sx = round(NSMidX(bRects[i]) - tot * 0.5);
        if (img) {
            [img drawInRect:NSMakeRect(sx, round(NSMidY(bRects[i]) - img.size.height * 0.5), img.size.width, img.size.height)
                   fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
            sx += img.size.width + 6.0;
        }
        [bLbls[(NSUInteger)i] drawAtPoint:NSMakePoint(sx, round(NSMidY(bRects[i]) - bsz.height * 0.5)) withAttributes:ba];
    }
}

- (void)updateSlider:(int)which atPoint:(NSPoint)p {
    if (which == 1) {
        double f = (p.x - _trackSliderBar.origin.x) / MAX(1.0, _trackSliderBar.size.width);
        f = MAX(0.0, MIN(1.0, f));
        double val = 0.40 + f * 1.80;
        _state.trackingSpeed = val;
        [self setNeedsDisplay:YES];
        [self.delegate ccSetTrackingSpeed:val];
    } else if (which == 2) {
        double f = (p.x - _scrollSliderBar.origin.x) / MAX(1.0, _scrollSliderBar.size.width);
        f = MAX(0.0, MIN(1.0, f));
        double val = 0.30 + f * 1.70;
        _state.scrollSpeed = val;
        [self setNeedsDisplay:YES];
        [self.delegate ccSetScrollSpeed:val];
    }
}

- (int)hitTestZone:(NSPoint)p {
    [self computeLayout];
    for (int i = 0; i < _zoneCount; ++i) {
        if (NSPointInRect(p, _zones[i].rect)) return i;
    }
    return -1;
}

- (void)fireZone:(int)idx {
    if (idx < 0 || idx >= _zoneCount || !self.delegate) return;
    BaldurCCHitZone z = _zones[idx];
    switch (z.action) {
        case kCCActDirectTouch:     [self.delegate ccSelectDirectTouch:YES]; break;
        case kCCActVirtualTrackpad: [self.delegate ccSelectDirectTouch:NO]; break;
        case kCCActToggleOsk:       [self.delegate ccToggleKeyboardManual]; break;
        case kCCActToggleDock:      [self.delegate ccToggleKeyboardDockMode]; break;
        case kCCActToggleAutoPopup: [self.delegate ccToggleAutoPopup]; break;
        case kCCActOskLayout:       [self.delegate ccSelectOskLayoutMode:(BaldurOskLayoutMode)z.param]; break;
        case kCCActGlassStyle:      [self.delegate ccSelectGlassStyle:(BaldurGlassStyle)z.param]; break;
        case kCCActUnlockRow:
            if (_state.unlockConfigured) [self.delegate ccToggleUnlockEnabled];
            else [self.delegate ccOpenUnlockSetup];
            break;
        case kCCActUnlockLockNow:   [self.delegate ccTriggerLockNow]; break;
        case kCCActUnlockSetup:     [self.delegate ccOpenUnlockSetup]; break;
        case kCCActNaturalScroll:   [self.delegate ccToggleNaturalScroll]; break;
        case kCCActTapToClick:      [self.delegate ccToggleTapToClick]; break;
        case kCCActTwoFingerRight:  [self.delegate ccToggleTwoFingerRightClick]; break;
        case kCCActTapDrag:         [self.delegate ccToggleTapDrag]; break;
        case kCCActAutoRotate:      [self.delegate ccSetRotationLocked:NO]; break;
        case kCCActLockRotate:      [self.delegate ccSetRotationLocked:YES]; break;
        case kCCActRot0:
        case kCCActRot90:
        case kCCActRot180:
        case kCCActRot270:          [self.delegate ccRotateToDeg:z.param]; break;
        case kCCActDynamicVol:      [self.delegate ccToggleDynamicVolumeKeys]; break;
        case kCCActRotFade:         [self.delegate ccToggleRotationFadeAnim]; break;
        case kCCActExtKbdHide:      [self.delegate ccToggleHideOskOnExternalKbd]; break;
        case kCCActRefreshRate:     [self.delegate ccSelectRefreshRateHz:z.param]; break;
        case kCCActScalePct:        [self.delegate ccSelectScalePercent:z.param]; break;
        case kCCActLockNowBottom:   [self.delegate ccTriggerLockNow]; break;
        case kCCActRestartAndroid:  [self.delegate ccRequestRestartToAndroid]; break;
        default: break;
    }
}

- (NSPoint)viewPointFromContainerPoint:(NSPoint)cp {
    double sy = self.scrollContainer ? self.scrollContainer.scrollY : 0.0;
    return NSMakePoint(cp.x, cp.y + sy);
}

- (void)beginInputAtContainerPoint:(NSPoint)cp {
    [self.scrollContainer stopMomentum];
    NSPoint vp = [self viewPointFromContainerPoint:cp];
    int idx = [self hitTestZone:vp];
    _pressedZone = idx;
    _draggingSlider = 0;
    _panMode = kBaldurPanUndecided;
    _startContainerPt = cp;
    _lastContainerPt = cp;
    _startScrollY = self.scrollContainer ? self.scrollContainer.scrollY : 0.0;
    _lastMoveTime = [NSDate timeIntervalSinceReferenceDate];
    _scrollVelY = 0.0;

    if (idx >= 0 && !(self.scrollContainer && self.scrollContainer.isScrollable)) {
        if (_zones[idx].action == kCCActSliderTrack) {
            _panMode = kBaldurPanSlider;
            _draggingSlider = 1;
            [self updateSlider:1 atPoint:vp];
        } else if (_zones[idx].action == kCCActSliderScroll) {
            _panMode = kBaldurPanSlider;
            _draggingSlider = 2;
            [self updateSlider:2 atPoint:vp];
        }
    }
}

- (void)moveInputAtContainerPoint:(NSPoint)cp {
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    NSPoint vp = [self viewPointFromContainerPoint:cp];
    double dx = cp.x - _startContainerPt.x;
    double dy = cp.y - _startContainerPt.y;

    if (_panMode == kBaldurPanUndecided) {
        BOOL onSlider = (_pressedZone >= 0 &&
                         (_zones[_pressedZone].action == kCCActSliderTrack ||
                          _zones[_pressedZone].action == kCCActSliderScroll));
        BOOL scrollable = (self.scrollContainer && self.scrollContainer.isScrollable);
        BaldurPanMode decided = baldur_cc_classify_pan(dx, dy, onSlider ? true : false, scrollable ? true : false);
        if (decided == kBaldurPanScroll) {
            _panMode = kBaldurPanScroll;
            _pressedZone = -1;
            _draggingSlider = 0;
            _startContainerPt = cp;
            _startScrollY = self.scrollContainer ? self.scrollContainer.scrollY : 0.0;
        } else if (decided == kBaldurPanSlider && _pressedZone >= 0) {
            _panMode = kBaldurPanSlider;
            _draggingSlider = (_zones[_pressedZone].action == kCCActSliderTrack) ? 1 : 2;
        }
    }

    if (_panMode == kBaldurPanScroll && self.scrollContainer) {
        double nextY = baldur_cc_apply_touch_pan(_startScrollY, _startContainerPt.y, cp.y,
                                                 self.bounds.size.height, self.scrollContainer.bounds.size.height);
        [self.scrollContainer setScrollY:nextY active:YES];
        double dt = now - _lastMoveTime;
        if (dt > 0.002 && dt < 0.15) {
            double instVel = -(cp.y - _lastContainerPt.y) / dt;
            _scrollVelY = _scrollVelY * 0.55 + instVel * 0.45;
        }
    } else if (_panMode == kBaldurPanSlider && _draggingSlider) {
        [self updateSlider:_draggingSlider atPoint:vp];
    }

    _lastContainerPt = cp;
    _lastMoveTime = now;
}

- (void)endInputAtContainerPoint:(NSPoint)cp {
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    NSPoint vp = [self viewPointFromContainerPoint:cp];

    if (_panMode == kBaldurPanScroll) {
        if (self.scrollContainer && fabs(_scrollVelY) > 65.0 && (now - _lastMoveTime) < 0.10) {
            [self.scrollContainer startMomentumWithVelocity:_scrollVelY];
        }
        _panMode = kBaldurPanUndecided;
        _draggingSlider = 0;
        _pressedZone = -1;
        return;
    }
    if (_panMode == kBaldurPanSlider && _draggingSlider) {
        [self updateSlider:_draggingSlider atPoint:vp];
        _panMode = kBaldurPanUndecided;
        _draggingSlider = 0;
        _pressedZone = -1;
        return;
    }

    int idx = (_pressedZone >= 0) ? _pressedZone : [self hitTestZone:vp];
    _panMode = kBaldurPanUndecided;
    _draggingSlider = 0;
    _pressedZone = -1;

    if (idx >= 0) {
        if (_zones[idx].action == kCCActSliderTrack) {
            [self updateSlider:1 atPoint:vp];
            return;
        }
        if (_zones[idx].action == kCCActSliderScroll) {
            [self updateSlider:2 atPoint:vp];
            return;
        }
        if (NSPointInRect(vp, NSInsetRect(_zones[idx].rect, -6.0, -6.0))) {
            [self fireZone:idx];
        }
    }
}

- (void)cancelInput {
    _panMode = kBaldurPanUndecided;
    _draggingSlider = 0;
    _pressedZone = -1;
    _scrollVelY = 0.0;
}

- (void)handleTouchEvent:(NSEvent *)event phase:(NSTouchPhase)phase inContainer:(BaldurCCScrollContainerView *)container {
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSTouch *t = [[event touchesMatchingPhase:phase inView:container] anyObject];
    if (!t) t = [[event touchesMatchingPhase:phase inView:nil] anyObject];
    if (!t) return;
    NSPoint cp = [t locationInView:container];
    if (phase == NSTouchPhaseBegan) {
        _activeTouchId = t.identity;
        [self beginInputAtContainerPoint:cp];
    } else if (phase == NSTouchPhaseMoved) {
        if (!_activeTouchId) {
            _activeTouchId = t.identity;
            [self beginInputAtContainerPoint:cp];
        } else if ([t.identity isEqual:_activeTouchId]) {
            [self moveInputAtContainerPoint:cp];
        }
    } else if (phase == NSTouchPhaseEnded || phase == NSTouchPhaseCancelled) {
        if (!_activeTouchId || [t.identity isEqual:_activeTouchId]) {
            _activeTouchId = nil;
            if (phase == NSTouchPhaseEnded) [self endInputAtContainerPoint:cp];
            else [self cancelInput];
        }
    }
}

- (void)mouseDown:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    NSPoint cp = self.scrollContainer
        ? [self.scrollContainer convertPoint:event.locationInWindow fromView:nil]
        : [self convertPoint:event.locationInWindow fromView:nil];
    [self beginInputAtContainerPoint:cp];
}
- (void)mouseDragged:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    NSPoint cp = self.scrollContainer
        ? [self.scrollContainer convertPoint:event.locationInWindow fromView:nil]
        : [self convertPoint:event.locationInWindow fromView:nil];
    [self moveInputAtContainerPoint:cp];
}
- (void)mouseUp:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    NSPoint cp = self.scrollContainer
        ? [self.scrollContainer convertPoint:event.locationInWindow fromView:nil]
        : [self convertPoint:event.locationInWindow fromView:nil];
    [self endInputAtContainerPoint:cp];
}
@end

// -----------------------------------------------------------------------------
// Liquid Glass Control Center Popover Controller (0% idle CPU when closed)
// -----------------------------------------------------------------------------
@interface BaldurControlCenterController : NSObject
@property (nonatomic, weak) id<BaldurControlCenterDelegate> delegate;
@property (nonatomic, readonly) BOOL visible;
- (void)toggleFromStatusButton:(NSStatusBarButton *)button withState:(BaldurControlCenterState *)state;
- (void)refreshState:(BaldurControlCenterState *)state;
- (void)hide;
@end

@implementation BaldurControlCenterController {
    BaldurKeyableGlassPanel *_panel;
    BaldurCCScrollContainerView *_scrollContainer;
    BaldurCCInteractiveView *_ccView;
    NSMutableArray<NSView *> *_cardBackdrops;
    BaldurGlassStyle _lastGlassStyle;
    id _globalClickMonitor;
    id _localEventMonitor;
    NSTimeInterval _lastHideTime;
}

- (BOOL)visible { return _panel != nil && _panel.isVisible; }

- (void)refreshState:(BaldurControlCenterState *)state {
    if (!_ccView) return;
    BOOL glassChanged = (state && state.glassStyle != _lastGlassStyle);
    _ccView.state = state;
    if (glassChanged) {
        _lastGlassStyle = state.glassStyle;
        [_ccView rebuildCardBackdrops:_cardBackdrops inHost:_scrollContainer.docHost];
    }
    [_ccView setNeedsDisplay:YES];
}

- (void)toggleFromStatusButton:(NSStatusBarButton *)button withState:(BaldurControlCenterState *)state {
    if (self.visible) {
        [self hide];
        return;
    }
    // Debounce click-outside immediately re-opening on the same status button tap
    if (([NSDate timeIntervalSinceReferenceDate] - _lastHideTime) < 0.15) return;

    NSScreen *scr = button.window.screen ?: [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
    CGFloat w = [BaldurCCInteractiveView preferredWidth];
    CGFloat contentH = [BaldurCCInteractiveView preferredHeight];
    CGFloat panelH = MIN(contentH, MAX(240.0, vf.size.height - 12.0));

    CGFloat x = round(NSMaxX(vf) - w - 10.0);
    if (button.window) {
        NSRect br = [button.window convertRectToScreen:button.frame];
        CGFloat cand = round(NSMidX(br) - w * 0.5);
        x = MAX(vf.origin.x + 8.0, MIN(NSMaxX(vf) - w - 8.0, cand));
    }
    CGFloat y = round(NSMaxY(vf) - panelH - 6.0);

    _panel = [[BaldurKeyableGlassPanel alloc] initWithContentRect:NSMakeRect(x, y, w, panelH)
                                                        styleMask:NSWindowStyleMaskBorderless
                                                          backing:NSBackingStoreBuffered
                                                            defer:NO];
    _panel.floatingPanel = YES;
    _panel.opaque = NO;
    _panel.backgroundColor = [NSColor clearColor];
    _panel.hasShadow = NO;
    _panel.hidesOnDeactivate = NO;
    _panel.level = NSPopUpMenuWindowLevel + 1;
    _panel.appearance = [NSAppearance appearanceNamed:NSAppearanceNameVibrantDark];
    _panel.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces
                              | NSWindowCollectionBehaviorFullScreenAuxiliary
                              | NSWindowCollectionBehaviorTransient;

    _cardBackdrops = [NSMutableArray array];
    _lastGlassStyle = state ? state.glassStyle : kBaldurGlassLiquid;
    _scrollContainer = [[BaldurCCScrollContainerView alloc] initWithViewportFrame:NSMakeRect(0, 0, w, panelH)
                                                                    contentHeight:contentH];
    _ccView = [[BaldurCCInteractiveView alloc] initWithFrame:NSMakeRect(0, 0, w, contentH)];
    _ccView.state = state;
    _ccView.delegate = self.delegate;
    _ccView.scrollContainer = _scrollContainer;
    _scrollContainer.ccView = _ccView;

    [_scrollContainer.docHost addSubview:_ccView];
    [_ccView rebuildCardBackdrops:_cardBackdrops inHost:_scrollContainer.docHost];
    _panel.contentView = _scrollContainer;

    _panel.alphaValue = 0.0;
    [NSApp activateIgnoringOtherApps:YES];
    [_panel makeKeyAndOrderFront:nil];
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.14;
        self->_panel.animator.alphaValue = 1.0;
    } completionHandler:nil];

    __weak typeof(self) weakSelf = self;
    _globalClickMonitor = [NSEvent addGlobalMonitorForEventsMatchingMask:(NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown)
                                                                 handler:^(NSEvent *ev) {
        (void)ev;
        [weakSelf hide];
    }];
    _localEventMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:(NSEventMaskKeyDown | NSEventMaskLeftMouseDown | NSEventMaskScrollWheel)
                                                               handler:^NSEvent *(NSEvent *ev) {
        BaldurControlCenterController *s = weakSelf;
        if (!s || !s->_panel) return ev;
        if (ev.type == NSEventTypeScrollWheel) {
            if (ev.window == s->_panel || NSPointInRect([NSEvent mouseLocation], s->_panel.frame)) {
                [s->_scrollContainer handleScrollWheel:ev];
                return nil;
            }
            return ev;
        }
        if (ev.type == NSEventTypeKeyDown) {
            if (ev.keyCode == 53) { // Esc
                [s hide];
                return nil;
            }
            if (ev.keyCode == 125) { [s->_scrollContainer scrollByPoints:48.0]; return nil; }
            if (ev.keyCode == 126) { [s->_scrollContainer scrollByPoints:-48.0]; return nil; }
            if (ev.keyCode == 121) { [s->_scrollContainer scrollByPoints:s->_scrollContainer.bounds.size.height * 0.8]; return nil; }
            if (ev.keyCode == 116) { [s->_scrollContainer scrollByPoints:-s->_scrollContainer.bounds.size.height * 0.8]; return nil; }
        }
        if (ev.type == NSEventTypeLeftMouseDown && ev.window != s->_panel) {
            [s hide];
        }
        return ev;
    }];
}

- (void)hide {
    if (!_panel) return;
    _lastHideTime = [NSDate timeIntervalSinceReferenceDate];
    if (_globalClickMonitor) { [NSEvent removeMonitor:_globalClickMonitor]; _globalClickMonitor = nil; }
    if (_localEventMonitor)  { [NSEvent removeMonitor:_localEventMonitor];  _localEventMonitor = nil; }
    [_scrollContainer stopMomentum];
    for (NSView *v in _cardBackdrops) {
        baldurSetGlassActive(v, NO);
    }
    [_cardBackdrops removeAllObjects];
    [_panel orderOut:nil];
    _ccView = nil;
    _scrollContainer = nil;
    _panel = nil; // Destroyed cleanly when closed -> 0.0% idle CPU
}
@end
