// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-osk: Liquid Glass Tablet Desktop UX Suite for Lenovo Legion Tab Y700 5th Gen
// (TB-323FU / baldur) running native macOS 27.3.
//
// Features (inspired by OPPO Pad Mini OPDTouchControl & OPDUnlock):
//   - Liquid Glass Control Center popover (Direct Touch / Virtual Trackpad / Virtual Keyboard /
//     Touch Unlock / Tracking & Scroll Sliders / Gestures / Auto-Rotate & Lock / 0/90/180/270 deg /
//     Dynamic Volume Keys / Rotation Fade / External Keyboard Auto-Hide / Refresh Rate & HiDPI)
//   - Liquid Glass Touch Lock Screen (4-digit PIN + 9-dot pattern gesture + OpenDirectory system password)
//   - Liquid Glass Rotation HUD pill + Dynamic Volume Keys (0/90/180/270 deg orientation alignment)
//   - Floating & Docked Liquid Glass Virtual Keyboard with iPadOS key flicks & zero-TCC HID injection
//   - Physical USB & Bluetooth keyboard detection: auto-hides OSK & suppresses auto-popup while
//     attached (excluding BaldurVirtualKbdHID 0x0627:0x0001, BaldurVkbdCtrlHID 0x1af4:0x4b42,
//     BaldurButtonsHID 0x1af4:0x5042, and gaming-mouse macro endpoints), with manual reveal anytime.
//   - 0% idle CPU design: all NSVisualEffectViews deactivated when hidden; transient windows torn down.

#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreServices/CoreServices.h>
#import <IOKit/IOKitLib.h>
#import <IOKit/hid/IOHIDManager.h>
#import <IOKit/hidsystem/ev_keymap.h>
#import <QuartzCore/QuartzCore.h>
#include <math.h>
#include <notify.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#import "BaldurOskCore.h"
#import "BaldurGlassCommon.h"
#import "BaldurTrackpadOverlay.h"
#import "BaldurLockScreen.h"
#import "BaldurControlCenter.h"

// -----------------------------------------------------------------------------
// USB HID Modifier & Key Constants
// -----------------------------------------------------------------------------
enum {
    kModCtrl  = 0x01,
    kModShift = 0x02,
    kModAlt   = 0x04,
    kModCmd   = 0x08,
};

enum {
    kActNone = 0,
    kActShift,
    kActCtrl,
    kActAlt,
    kActCmd,
    kActFn,
    kActDockToggle,
    kActLayerCycle,
    kActLayerABC,
    kActLayer123,
    kActLayerSym,
    kActGlobe,
    kActDismiss,
};

enum {
    kStyleStd = 0,
    kStyleFunc = 1,
    kStyleAccent = 2,
    kStyleTopBar = 3,
    kStyleSpace = 4,
};

typedef struct {
    const char *label;      // Main text label (if sfSymbol == NULL)
    const char *sfSymbol;   // Native SF Symbol name (preferred over text when non-NULL)
    const char *flickLabel; // Top-left secondary flick label (e.g. "1", "@", "%")
    uint8_t hid;
    uint8_t mods;
    uint8_t flickHid;
    uint8_t flickMods;
    uint8_t action;
    float weight;
    uint8_t style;
    uint8_t repeatable;
} KeySpec;

// Display & HiDPI helpers live in BaldurGlassCommon.h

// -----------------------------------------------------------------------------
// Zero-TCC Kernel HID Bridge (BaldurVkbdCtrlHID 0x1af4:0x4b42, UsagePage 0xFF00, Feature ID 7)
// -----------------------------------------------------------------------------
@interface BaldurHidKbd : NSObject
@property (nonatomic, readonly) BOOL connected;
@property (nonatomic, copy) void (^onConnectionChanged)(BOOL connected);
- (void)start;
- (void)sendMods:(uint8_t)mods key:(uint8_t)hid;
@end

@implementation BaldurHidKbd {
    IOHIDManagerRef _mgr;
    IOHIDDeviceRef _dev;
    BOOL _keyDown;
    uint64_t _tapSeq;
    int _logCount;
}

static void onDeviceMatched(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef dev) {
    (void)res; (void)sender;
    [(__bridge BaldurHidKbd *)ctx attachDevice:dev];
}

static void onDeviceRemoved(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef dev) {
    (void)res; (void)sender;
    [(__bridge BaldurHidKbd *)ctx detachDevice:dev];
}

- (BOOL)connected { return _dev != NULL; }

- (void)attachDevice:(IOHIDDeviceRef)dev {
    if (!dev || dev == _dev) return;
    if (_dev) {
        IOHIDDeviceClose(_dev, kIOHIDOptionsTypeNone);
        CFRelease(_dev);
        _dev = NULL;
    }
    CFRetain(dev);
    IOReturn rc = IOHIDDeviceOpen(dev, kIOHIDOptionsTypeNone);
    oskLog("BaldurHidKbd: attachDevice open rc=0x%x", (unsigned)rc);
    if (rc == kIOReturnSuccess || rc == kIOReturnExclusiveAccess) {
        _dev = dev;
        if (self.onConnectionChanged) self.onConnectionChanged(YES);
    } else {
        CFRelease(dev);
    }
}

- (void)detachDevice:(IOHIDDeviceRef)dev {
    if (dev != _dev) return;
    if (_dev) {
        IOHIDDeviceClose(_dev, kIOHIDOptionsTypeNone);
        CFRelease(_dev);
        _dev = NULL;
    }
    oskLog("BaldurHidKbd: detached");
    if (self.onConnectionChanged) self.onConnectionChanged(NO);
}

- (void)start {
    _mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (!_mgr) {
        oskLog("BaldurHidKbd: IOHIDManagerCreate failed");
        return;
    }
    NSDictionary *match = @{
        @(kIOHIDVendorIDKey):  @(0x1AF4),
        @(kIOHIDProductIDKey): @(0x4B42),
    };
    IOHIDManagerSetDeviceMatching(_mgr, (__bridge CFDictionaryRef)match);
    IOHIDManagerRegisterDeviceMatchingCallback(_mgr, onDeviceMatched, (__bridge void *)self);
    IOHIDManagerRegisterDeviceRemovalCallback(_mgr, onDeviceRemoved, (__bridge void *)self);
    IOHIDManagerScheduleWithRunLoop(_mgr, CFRunLoopGetMain(), kCFRunLoopCommonModes);
    IOReturn orc = IOHIDManagerOpen(_mgr, kIOHIDOptionsTypeNone);
    oskLog("BaldurHidKbd: manager open rc=0x%x", (unsigned)orc);

    CFSetRef set = IOHIDManagerCopyDevices(_mgr);
    if (set) {
        CFIndex n = CFSetGetCount(set);
        oskLog("BaldurHidKbd: initial matched count=%ld", (long)n);
        if (n > 0) {
            IOHIDDeviceRef devs[4];
            CFSetGetValues(set, (const void **)devs);
            [self attachDevice:devs[0]];
        }
        CFRelease(set);
    } else {
        oskLog("BaldurHidKbd: initial matched set=NULL");
    }
}

- (IOReturn)writeReportMods:(uint8_t)mods key:(uint8_t)hid {
    if (!_dev) return kIOReturnNotAttached;
    uint8_t pkt[8] = { 7, mods, hid, 0, 0, 0, 0, 0 };
    IOReturn rc = IOHIDDeviceSetReport(_dev, kIOHIDReportTypeFeature, 7, pkt, sizeof(pkt));
    if (rc != kIOReturnSuccess) {
        rc = IOHIDDeviceSetReport(_dev, kIOHIDReportTypeFeature, 7, pkt + 1, sizeof(pkt) - 1);
    }
    return rc;
}

- (void)sendMods:(uint8_t)mods key:(uint8_t)hid {
    if (!_dev) {
        if (_logCount < 20) {
            _logCount++;
            oskLog("BaldurHidKbd: tap dropped (no device) mods=0x%02x hid=0x%02x", mods, hid);
        }
        return;
    }
    if (_keyDown) {
        (void)[self writeReportMods:0 key:0];
        _keyDown = NO;
    }
    IOReturn rc = [self writeReportMods:mods key:hid];
    if (_logCount < 25 || rc != kIOReturnSuccess) {
        _logCount++;
        oskLog("BaldurHidKbd: tap down mods=0x%02x hid=0x%02x rc=0x%x", mods, hid, (unsigned)rc);
    }
    _keyDown = YES;
    uint64_t seq = ++_tapSeq;
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(20 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurHidKbd *s = weakSelf;
        if (!s || s->_tapSeq != seq || !s->_keyDown) return;
        (void)[s writeReportMods:0 key:0];
        s->_keyDown = NO;
    });
}
@end

// -----------------------------------------------------------------------------
// OPPO Pad Mini / iPadOS Liquid Glass Key Layouts
// -----------------------------------------------------------------------------

// Top Utility Bar (Normal: Cmd, Dock/Float, fn, ^C, ^D, ^L, ^R, Esc, Home, End)
static const KeySpec kTopBarMain[] = {
    {NULL,   "command",          NULL, 0,    0,        0, 0, kActCmd,        1.00f, kStyleTopBar, 0},
    {NULL,   "rectangle.bottomthird.inset.filled", NULL, 0, 0, 0, 0, kActDockToggle, 1.05f, kStyleAccent, 0},
    {"fn",   NULL,               NULL, 0,    0,        0, 0, kActFn,         0.95f, kStyleTopBar, 0},
    {"^C",   NULL,               NULL, 0x06, kModCtrl, 0, 0, 0,              0.95f, kStyleTopBar, 0},
    {"^D",   NULL,               NULL, 0x07, kModCtrl, 0, 0, 0,              0.95f, kStyleTopBar, 0},
    {"^L",   NULL,               NULL, 0x0F, kModCtrl, 0, 0, 0,              0.95f, kStyleTopBar, 0},
    {"^R",   NULL,               NULL, 0x15, kModCtrl, 0, 0, 0,              0.95f, kStyleTopBar, 0},
    {NULL,   "escape",           NULL, 0x29, 0,        0, 0, 0,              0.95f, kStyleTopBar, 0},
    {"Home", NULL,               NULL, 0x4A, 0,        0, 0, 0,              1.18f, kStyleTopBar, 0},
    {"End",  NULL,               NULL, 0x4D, 0,        0, 0, 0,              1.02f, kStyleTopBar, 0},
};

// Top Utility Bar when "fn" is active (Cmd, Dock/Float, fn, Tab, Ctrl, Opt, Up, Down, PgUp, PgDn)
static const KeySpec kTopBarFn[] = {
    {NULL,   "command",          NULL, 0,    0,        0, 0, kActCmd,        1.00f, kStyleTopBar, 0},
    {NULL,   "rectangle.bottomthird.inset.filled", NULL, 0, 0, 0, 0, kActDockToggle, 1.05f, kStyleAccent, 0},
    {"fn",   NULL,               NULL, 0,    0,        0, 0, kActFn,         0.95f, kStyleTopBar, 0},
    {"Tab",  NULL,               NULL, 0x2B, 0,        0, 0, 0,              1.05f, kStyleTopBar, 0},
    {"Ctrl", NULL,               NULL, 0,    0,        0, 0, kActCtrl,       1.05f, kStyleTopBar, 0},
    {NULL,   "option",           NULL, 0,    0,        0, 0, kActAlt,        0.95f, kStyleTopBar, 0},
    {NULL,   "arrow.up",         NULL, 0x52, 0,        0, 0, 0,              0.95f, kStyleTopBar, 1},
    {NULL,   "arrow.down",       NULL, 0x51, 0,        0, 0, 0,              0.95f, kStyleTopBar, 1},
    {"PgUp", NULL,               NULL, 0x4B, 0,        0, 0, 0,              1.05f, kStyleTopBar, 0},
    {"PgDn", NULL,               NULL, 0x4E, 0,        0, 0, 0,              1.05f, kStyleTopBar, 0},
};

// ABC Layer with iPadOS Flick-Down Secondary Numbers & Symbols
static const KeySpec kAbcRow1[] = {
    {"q", NULL, "1", 0x14, 0, 0x1E, 0,        0, 1.00f, kStyleStd,  0},
    {"w", NULL, "2", 0x1A, 0, 0x1F, 0,        0, 1.00f, kStyleStd,  0},
    {"e", NULL, "3", 0x08, 0, 0x20, 0,        0, 1.00f, kStyleStd,  0},
    {"r", NULL, "4", 0x15, 0, 0x21, 0,        0, 1.00f, kStyleStd,  0},
    {"t", NULL, "5", 0x17, 0, 0x22, 0,        0, 1.00f, kStyleStd,  0},
    {"y", NULL, "6", 0x1C, 0, 0x23, 0,        0, 1.00f, kStyleStd,  0},
    {"u", NULL, "7", 0x18, 0, 0x24, 0,        0, 1.00f, kStyleStd,  0},
    {"i", NULL, "8", 0x0C, 0, 0x25, 0,        0, 1.00f, kStyleStd,  0},
    {"o", NULL, "9", 0x12, 0, 0x26, 0,        0, 1.00f, kStyleStd,  0},
    {"p", NULL, "0", 0x13, 0, 0x27, 0,        0, 1.00f, kStyleStd,  0},
    {NULL, "delete.left", NULL, 0x2A, 0, 0, 0, 0, 1.15f, kStyleFunc, 1},
};

static const KeySpec kAbcRow2[] = {
    {"a", NULL, "@",  0x04, 0, 0x1F, kModShift, 0, 1.00f, kStyleStd,    0},
    {"s", NULL, "#",  0x16, 0, 0x20, kModShift, 0, 1.00f, kStyleStd,    0},
    {"d", NULL, "$",  0x07, 0, 0x21, kModShift, 0, 1.00f, kStyleStd,    0},
    {"f", NULL, "&",  0x09, 0, 0x24, kModShift, 0, 1.00f, kStyleStd,    0},
    {"g", NULL, "*",  0x0A, 0, 0x25, kModShift, 0, 1.00f, kStyleStd,    0},
    {"h", NULL, "(",  0x0B, 0, 0x26, kModShift, 0, 1.00f, kStyleStd,    0},
    {"j", NULL, ")",  0x0D, 0, 0x27, kModShift, 0, 1.00f, kStyleStd,    0},
    {"k", NULL, "'",  0x0E, 0, 0x34, 0,         0, 1.00f, kStyleStd,    0},
    {"l", NULL, "\"", 0x0F, 0, 0x34, kModShift, 0, 1.00f, kStyleStd,    0},
    {NULL, "return.left", NULL, 0x28, 0, 0, 0,  0, 1.65f, kStyleAccent, 0},
};

static const KeySpec kAbcRow3[] = {
    {NULL, "shift", NULL, 0, 0, 0, 0, kActShift, 1.35f, kStyleFunc, 0},
    {"z", NULL, "%",  0x1D, 0, 0x22, kModShift, 0, 1.00f, kStyleStd, 0},
    {"x", NULL, "-",  0x1B, 0, 0x2D, 0,         0, 1.00f, kStyleStd, 0},
    {"c", NULL, "+",  0x06, 0, 0x2E, kModShift, 0, 1.00f, kStyleStd, 0},
    {"v", NULL, "=",  0x19, 0, 0x2E, 0,         0, 1.00f, kStyleStd, 0},
    {"b", NULL, "/",  0x05, 0, 0x38, 0,         0, 1.00f, kStyleStd, 0},
    {"n", NULL, "!",  0x11, 0, 0x1E, kModShift, 0, 1.00f, kStyleStd, 0},
    {"m", NULL, "?",  0x10, 0, 0x38, kModShift, 0, 1.00f, kStyleStd, 0},
    {",", NULL, ";",  0x36, 0, 0x33, 0,         0, 0.90f, kStyleStd, 0},
    {".", NULL, ":",  0x37, 0, 0x33, kModShift, 0, 0.90f, kStyleStd, 0},
};

static const KeySpec kAbcRow4[] = {
    {".?123", NULL, NULL, 0,    0, 0, 0, kActLayer123, 1.35f, kStyleFunc,  0},
    {NULL, "globe", NULL, 0,    0, 0, 0, kActGlobe,    1.00f, kStyleFunc,  0},
    {NULL, "command", NULL, 0,  0, 0, 0, kActCmd,      1.00f, kStyleFunc,  0},
    {"ABC", NULL, NULL,   0x2C, 0, 0, 0, 0,            4.10f, kStyleSpace, 0},
    {NULL, "arrow.left",  NULL, 0x50, 0, 0, 0, 0,      1.00f, kStyleFunc,  1},
    {NULL, "arrow.right", NULL, 0x4F, 0, 0, 0, 0,      1.00f, kStyleFunc,  1},
    {NULL, "keyboard.chevron.compact.down", NULL, 0, 0, 0, 0, kActDismiss, 1.20f, kStyleFunc, 0},
};

// 123 Numbers & Punctuation Layer
static const KeySpec kNumRow1[] = {
    {"1", NULL, NULL, 0x1E, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"2", NULL, NULL, 0x1F, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"3", NULL, NULL, 0x20, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"4", NULL, NULL, 0x21, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"5", NULL, NULL, 0x22, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"6", NULL, NULL, 0x23, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"7", NULL, NULL, 0x24, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"8", NULL, NULL, 0x25, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"9", NULL, NULL, 0x26, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"0", NULL, NULL, 0x27, 0, 0, 0, 0, 1.00f, kStyleStd,  0},
    {NULL, "delete.left", NULL, 0x2A, 0, 0, 0, 0, 1.15f, kStyleFunc, 1},
};

static const KeySpec kNumRow2[] = {
    {"-",  NULL, NULL, 0x2D, 0,         0, 0, 0, 1.00f, kStyleStd,    0},
    {"/",  NULL, NULL, 0x38, 0,         0, 0, 0, 1.00f, kStyleStd,    0},
    {":",  NULL, NULL, 0x33, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {";",  NULL, NULL, 0x33, 0,         0, 0, 0, 1.00f, kStyleStd,    0},
    {"(",  NULL, NULL, 0x26, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {")",  NULL, NULL, 0x27, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {"$",  NULL, NULL, 0x21, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {"&",  NULL, NULL, 0x24, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {"@",  NULL, NULL, 0x1F, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {NULL, "return.left", NULL, 0x28, 0, 0, 0, 0, 1.65f, kStyleAccent, 0},
};

static const KeySpec kNumRow3[] = {
    {"#+=", NULL, NULL, 0,    0,         0, 0, kActLayerSym, 1.35f, kStyleFunc, 0},
    {".",   NULL, NULL, 0x37, 0,         0, 0, 0,            1.00f, kStyleStd,  0},
    {",",   NULL, NULL, 0x36, 0,         0, 0, 0,            1.00f, kStyleStd,  0},
    {"?",   NULL, NULL, 0x38, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {"!",   NULL, NULL, 0x1E, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {"'",   NULL, NULL, 0x34, 0,         0, 0, 0,            1.00f, kStyleStd,  0},
    {"\"",  NULL, NULL, 0x34, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {"_",   NULL, NULL, 0x2D, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {"=",   NULL, NULL, 0x2E, 0,         0, 0, 0,            0.90f, kStyleStd,  0},
    {"+",   NULL, NULL, 0x2E, kModShift, 0, 0, 0,            0.90f, kStyleStd,  0},
};

static const KeySpec kNumRow4[] = {
    {"ABC", NULL, NULL,  0,    0, 0, 0, kActLayerABC, 1.35f, kStyleFunc,  0},
    {NULL, "globe", NULL, 0,   0, 0, 0, kActGlobe,    1.00f, kStyleFunc,  0},
    {NULL, "command", NULL, 0, 0, 0, 0, kActCmd,      1.00f, kStyleFunc,  0},
    {"123", NULL, NULL,  0x2C, 0, 0, 0, 0,            4.10f, kStyleSpace, 0},
    {NULL, "arrow.left",  NULL, 0x50, 0, 0, 0, 0,     1.00f, kStyleFunc,  1},
    {NULL, "arrow.right", NULL, 0x4F, 0, 0, 0, 0,     1.00f, kStyleFunc,  1},
    {NULL, "keyboard.chevron.compact.down", NULL, 0, 0, 0, 0, kActDismiss, 1.20f, kStyleFunc, 0},
};

// #+= Symbols Layer
static const KeySpec kSymRow1[] = {
    {"[", NULL, NULL, 0x2F, 0,         0, 0, 0, 1.00f, kStyleStd,  0},
    {"]", NULL, NULL, 0x30, 0,         0, 0, 0, 1.00f, kStyleStd,  0},
    {"{", NULL, NULL, 0x2F, kModShift, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"}", NULL, NULL, 0x30, kModShift, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"#", NULL, NULL, 0x20, kModShift, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"%", NULL, NULL, 0x22, kModShift, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"^", NULL, NULL, 0x23, kModShift, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"*", NULL, NULL, 0x25, kModShift, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"+", NULL, NULL, 0x2E, kModShift, 0, 0, 0, 1.00f, kStyleStd,  0},
    {"=", NULL, NULL, 0x2E, 0,         0, 0, 0, 1.00f, kStyleStd,  0},
    {NULL, "delete.left", NULL, 0x2A, 0, 0, 0, 0, 1.15f, kStyleFunc, 1},
};

static const KeySpec kSymRow2[] = {
    {"_",  NULL, NULL, 0x2D, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {"\\", NULL, NULL, 0x31, 0,         0, 0, 0, 1.00f, kStyleStd,    0},
    {"|",  NULL, NULL, 0x31, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {"~",  NULL, NULL, 0x35, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {"<",  NULL, NULL, 0x36, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {">",  NULL, NULL, 0x37, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {"`",  NULL, NULL, 0x35, 0,         0, 0, 0, 1.00f, kStyleStd,    0},
    {"/",  NULL, NULL, 0x38, 0,         0, 0, 0, 1.00f, kStyleStd,    0},
    {"?",  NULL, NULL, 0x38, kModShift, 0, 0, 0, 1.00f, kStyleStd,    0},
    {NULL, "return.left", NULL, 0x28, 0, 0, 0, 0, 1.65f, kStyleAccent, 0},
};

static const KeySpec kSymRow3[] = {
    {"123", NULL, NULL, 0,    0,         0, 0, kActLayer123, 1.35f, kStyleFunc, 0},
    {".",   NULL, NULL, 0x37, 0,         0, 0, 0,            1.00f, kStyleStd,  0},
    {",",   NULL, NULL, 0x36, 0,         0, 0, 0,            1.00f, kStyleStd,  0},
    {";",   NULL, NULL, 0x33, 0,         0, 0, 0,            1.00f, kStyleStd,  0},
    {":",   NULL, NULL, 0x33, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {"(",   NULL, NULL, 0x26, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {")",   NULL, NULL, 0x27, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {"\"",  NULL, NULL, 0x34, kModShift, 0, 0, 0,            1.00f, kStyleStd,  0},
    {"'",   NULL, NULL, 0x34, 0,         0, 0, 0,            0.90f, kStyleStd,  0},
    {"!",   NULL, NULL, 0x1E, kModShift, 0, 0, 0,            0.90f, kStyleStd,  0},
};

typedef struct {
    const KeySpec *keys;
    int count;
    float sideInset;
} RowSpec;

typedef struct {
    NSRect rect;
    KeySpec spec;
} DrawnKey;

// Native SF Symbol helper lives in BaldurGlassCommon.h

// -----------------------------------------------------------------------------
// Liquid Glass Keyboard Keyplane View (NSView over NSVisualEffectView)
// -----------------------------------------------------------------------------
// Direct-Touch NSGestureRecognizer (macOS 27.3 AppKit routes direct touches inside
// non-activating panels reliably through NSGestureRecognizer with allowedTouchTypes = Direct!)
@class BaldurGlassKeyView;
@interface BaldurDirectTouchGR : NSGestureRecognizer
@property (nonatomic, weak) BaldurGlassKeyView *keyView;
- (instancetype)initWithKeyView:(BaldurGlassKeyView *)kv;
@end

@interface BaldurGlassKeyView : NSView
@property (nonatomic, strong) BaldurHidKbd *hid;
@property (nonatomic, assign) BOOL dockedMode;
@property (nonatomic, copy) void (^onHideRequested)(void);
@property (nonatomic, copy) void (^onToggleDockMode)(void);
@property (nonatomic, copy) void (^onUserResized)(NSSize newSize);
- (void)handleDirectTouchEvent:(NSEvent *)event phase:(NSTouchPhase)phase;
- (BOOL)hasActiveDirectContact;
@end

@implementation BaldurDirectTouchGR
- (instancetype)initWithKeyView:(BaldurGlassKeyView *)kv {
    self = [super initWithTarget:nil action:nil];
    if (self) {
        _keyView = kv;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        self.delaysPrimaryMouseButtonEvents = NO;
    }
    return self;
}
- (void)touchesBeganWithEvent:(NSEvent *)event {
    [self.keyView handleDirectTouchEvent:event phase:NSTouchPhaseBegan];
    if (self.state == NSGestureRecognizerStatePossible) self.state = NSGestureRecognizerStateBegan;
    else if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesMovedWithEvent:(NSEvent *)event {
    [self.keyView handleDirectTouchEvent:event phase:NSTouchPhaseMoved];
    if (self.state == NSGestureRecognizerStateBegan || self.state == NSGestureRecognizerStateChanged) self.state = NSGestureRecognizerStateChanged;
}
- (void)touchesEndedWithEvent:(NSEvent *)event {
    [self.keyView handleDirectTouchEvent:event phase:NSTouchPhaseEnded];
    if (![self.keyView hasActiveDirectContact]) self.state = NSGestureRecognizerStateEnded;
}
- (void)touchesCancelledWithEvent:(NSEvent *)event {
    [self.keyView handleDirectTouchEvent:event phase:NSTouchPhaseCancelled];
    if (![self.keyView hasActiveDirectContact]) self.state = NSGestureRecognizerStateCancelled;
}
@end

@implementation BaldurGlassKeyView {
    int _layer;          // 0=ABC, 1=123, 2=#+=
    int _shiftState;     // 0=off, 1=one-shot, 2=caps
    BOOL _ctrlOn, _altOn, _cmdOn, _fnOn;
    NSTimeInterval _lastShiftTap;

    DrawnKey _keys[64];
    int _keyCount;
    NSRect _grabberRect;
    NSRect _resizeGripRect;

    int _pressedIdx;
    BOOL _flickEngaged;
    NSPoint _downViewPt;
    NSTimer *_repeatTimer;

    BOOL _draggingWin;
    BOOL _resizingWin;
    NSPoint _dragStartScreen;
    NSRect _dragStartFrame;
    id _activeTouchId;
    NSTimeInterval _lastDirectTouchTime;
    int _inputLogCount;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        _pressedIdx = -1;
        self.wantsLayer = YES;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
        [self addGestureRecognizer:[[BaldurDirectTouchGR alloc] initWithKeyView:self]];
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { (void)event; return YES; }
- (BOOL)acceptsFirstResponder { return NO; }
- (BOOL)mouseDownCanMoveWindow { return NO; }
- (BOOL)hasActiveDirectContact { return _activeTouchId != nil; }

- (void)buildLayout {
    _keyCount = 0;
    NSRect b = self.bounds;
    CGFloat padX = self.dockedMode ? 12.0 : 10.0;
    CGFloat padTop = 10.0;
    CGFloat grabH = self.dockedMode ? 6.0 : 14.0;
    CGFloat gapX = self.dockedMode ? 6.5 : 5.5;
    CGFloat gapY = self.dockedMode ? 7.0 : 6.0;

    RowSpec rows[5];
    if (_fnOn) {
        rows[0] = (RowSpec){ kTopBarFn, (int)(sizeof(kTopBarFn)/sizeof(KeySpec)), 0.0f };
    } else {
        rows[0] = (RowSpec){ kTopBarMain, (int)(sizeof(kTopBarMain)/sizeof(KeySpec)), 0.0f };
    }
    if (_layer == 0) {
        rows[1] = (RowSpec){ kAbcRow1, (int)(sizeof(kAbcRow1)/sizeof(KeySpec)), 0.0f };
        rows[2] = (RowSpec){ kAbcRow2, (int)(sizeof(kAbcRow2)/sizeof(KeySpec)), self.dockedMode ? 12.0f : 5.0f };
        rows[3] = (RowSpec){ kAbcRow3, (int)(sizeof(kAbcRow3)/sizeof(KeySpec)), 0.0f };
        rows[4] = (RowSpec){ kAbcRow4, (int)(sizeof(kAbcRow4)/sizeof(KeySpec)), 0.0f };
    } else if (_layer == 1) {
        rows[1] = (RowSpec){ kNumRow1, (int)(sizeof(kNumRow1)/sizeof(KeySpec)), 0.0f };
        rows[2] = (RowSpec){ kNumRow2, (int)(sizeof(kNumRow2)/sizeof(KeySpec)), self.dockedMode ? 12.0f : 5.0f };
        rows[3] = (RowSpec){ kNumRow3, (int)(sizeof(kNumRow3)/sizeof(KeySpec)), 0.0f };
        rows[4] = (RowSpec){ kNumRow4, (int)(sizeof(kNumRow4)/sizeof(KeySpec)), 0.0f };
    } else {
        rows[1] = (RowSpec){ kSymRow1, (int)(sizeof(kSymRow1)/sizeof(KeySpec)), 0.0f };
        rows[2] = (RowSpec){ kSymRow2, (int)(sizeof(kSymRow2)/sizeof(KeySpec)), self.dockedMode ? 12.0f : 5.0f };
        rows[3] = (RowSpec){ kSymRow3, (int)(sizeof(kSymRow3)/sizeof(KeySpec)), 0.0f };
        rows[4] = (RowSpec){ kNumRow4, (int)(sizeof(kNumRow4)/sizeof(KeySpec)), 0.0f };
    }

    CGFloat availH = b.size.height - padTop - grabH - gapY * 4.0;
    CGFloat topBarH = round(MAX(22.0, availH * 0.145));
    CGFloat mainRowH = floor((availH - topBarH) / 4.0);
    CGFloat y = padTop;

    for (int r = 0; r < 5; ++r) {
        CGFloat rowH = (r == 0) ? topBarH : mainRowH;
        float totalW = 0.0f;
        for (int i = 0; i < rows[r].count; ++i) totalW += rows[r].keys[i].weight;
        CGFloat innerX = padX + rows[r].sideInset;
        CGFloat innerW = b.size.width - 2.0 * padX - 2.0 * rows[r].sideInset;
        CGFloat usableW = innerW - gapX * (rows[r].count - 1);
        CGFloat x = innerX;
        CGFloat rowY = round(y);
        CGFloat rowHR = round(rowH);
        for (int i = 0; i < rows[r].count && _keyCount < 64; ++i) {
            CGFloat rawW = usableW * (rows[r].keys[i].weight / totalW);
            CGFloat rx = round(x);
            CGFloat rw = (i == rows[r].count - 1) ? round(innerX + innerW - rx) : round(x + rawW - rx);
            _keys[_keyCount].rect = NSMakeRect(rx, rowY, MAX(8.0, rw), rowHR);
            _keys[_keyCount].spec = rows[r].keys[i];
            _keyCount++;
            x += rawW + gapX;
        }
        y += rowH + gapY;
    }

    // Centered floating drag grabber capsule + bottom-right resize grip
    _grabberRect = NSMakeRect(round((b.size.width - 44.0) * 0.5), round(b.size.height - 9.0), 44.0, 4.0);
    _resizeGripRect = NSMakeRect(round(b.size.width - 20.0), round(b.size.height - 20.0), 20.0, 20.0);
}

- (BOOL)isKeyActive:(const KeySpec *)sp {
    switch (sp->action) {
        case kActShift: return _shiftState > 0;
        case kActCtrl:  return _ctrlOn;
        case kActAlt:   return _altOn;
        case kActCmd:   return _cmdOn;
        case kActFn:    return _fnOn;
        default:        return NO;
    }
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    [self buildLayout];
    NSRect b = self.bounds;

    // Apple Liquid Glass keyboard card backing
    baldurDrawGlassCard(b, 24.0, 0.78, 0.26);

    CGFloat scale = MAX(0.75, MIN(1.35, b.size.height / 238.0));

    for (int i = 0; i < _keyCount; ++i) {
        NSRect kr = _keys[i].rect;
        const KeySpec *sp = &_keys[i].spec;
        BOOL pressed = (i == _pressedIdx);
        BOOL active = [self isKeyActive:sp];
        BOOL flicking = (pressed && _flickEngaged && sp->flickLabel != NULL);

        CGFloat corner = (sp->style == kStyleTopBar) ? 8.0 : 9.5;
        NSColor *fill = nil;
        NSColor *stroke = nil;
        NSColor *fg = [NSColor colorWithWhite:0.99 alpha:0.97];
        CGFloat sheenTopAlpha = 0.22;

        if (sp->style == kStyleAccent) {
            fill = pressed
                ? [NSColor colorWithSRGBRed:0.24 green:0.64 blue:1.00 alpha:0.98]
                : [NSColor colorWithSRGBRed:0.04 green:0.52 blue:1.00 alpha:0.94];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.42];
            sheenTopAlpha = 0.28;
            fg = [NSColor whiteColor];
        } else if (active) {
            fill = [NSColor colorWithSRGBRed:0.04 green:0.52 blue:1.00 alpha:0.86];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.42];
            sheenTopAlpha = 0.26;
            fg = [NSColor whiteColor];
        } else if (sp->style == kStyleTopBar) {
            fill = pressed
                ? [NSColor colorWithWhite:1.0 alpha:0.40]
                : [NSColor colorWithWhite:1.0 alpha:0.10];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.16];
            sheenTopAlpha = 0.14;
            fg = [NSColor colorWithWhite:0.96 alpha:0.94];
        } else if (sp->style == kStyleFunc) {
            fill = pressed
                ? [NSColor colorWithWhite:1.0 alpha:0.38]
                : [NSColor colorWithWhite:1.0 alpha:0.11];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.16];
            sheenTopAlpha = 0.14;
            fg = [NSColor colorWithWhite:0.96 alpha:0.94];
        } else if (sp->style == kStyleSpace) {
            fill = pressed
                ? [NSColor colorWithWhite:1.0 alpha:0.42]
                : [NSColor colorWithWhite:1.0 alpha:0.17];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.22];
            sheenTopAlpha = 0.20;
            fg = [NSColor colorWithWhite:0.96 alpha:0.88];
        } else {
            // Frosted Liquid Glass letter keycap
            fill = pressed
                ? [NSColor colorWithWhite:1.0 alpha:0.44]
                : [NSColor colorWithWhite:1.0 alpha:0.20];
            stroke = [NSColor colorWithWhite:1.0 alpha:0.22];
            sheenTopAlpha = pressed ? 0.30 : 0.22;
        }

        // Soft keycap elevation shadow
        NSBezierPath *shadowP = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(kr.origin.x, kr.origin.y + 1.0, kr.size.width, kr.size.height)
                                                                xRadius:corner yRadius:corner];
        [[NSColor colorWithWhite:0.0 alpha:0.32] setFill];
        [shadowP fill];

        NSBezierPath *kp = [NSBezierPath bezierPathWithRoundedRect:kr xRadius:corner yRadius:corner];
        [fill setFill];
        [kp fill];

        // Delicate top-edge Liquid Glass specular gradient inside each keycap
        [NSGraphicsContext saveGraphicsState];
        [kp addClip];
        CGFloat kSheenH = MAX(8.0, kr.size.height * 0.40);
        NSGradient *kSheen = [[NSGradient alloc]
            initWithStartingColor:[NSColor colorWithWhite:1.0 alpha:sheenTopAlpha]
                      endingColor:[NSColor colorWithWhite:1.0 alpha:0.0]];
        [kSheen drawInRect:NSMakeRect(kr.origin.x, kr.origin.y, kr.size.width, kSheenH) angle:90.0];
        [NSGraphicsContext restoreGraphicsState];

        [stroke setStroke];
        kp.lineWidth = (sp->style == kStyleAccent || active) ? 0.85 : 0.65;
        [kp stroke];

        // Draw top-left secondary flick hint (e.g. 1..0, @#$&*()'"+-/!?)
        if (sp->flickLabel) {
            NSString *fl = [NSString stringWithUTF8String:sp->flickLabel];
            CGFloat flSize = flicking ? round(16.0 * scale) : round(9.5 * scale);
            NSFont *flFont = [NSFont systemFontOfSize:flSize weight:(flicking ? NSFontWeightSemibold : NSFontWeightRegular)];
            NSColor *flColor = flicking
                ? [NSColor whiteColor]
                : [NSColor colorWithWhite:0.92 alpha:0.54];
            NSDictionary *fa = @{ NSFontAttributeName: flFont, NSForegroundColorAttributeName: flColor };
            NSSize fsz = [fl sizeWithAttributes:fa];
            if (flicking) {
                [fl drawAtPoint:NSMakePoint(kr.origin.x + (kr.size.width - fsz.width) * 0.5,
                                            kr.origin.y + (kr.size.height - fsz.height) * 0.5)
                 withAttributes:fa];
                continue;
            } else {
                [fl drawAtPoint:NSMakePoint(kr.origin.x + 3.5, kr.origin.y + 1.5) withAttributes:fa];
            }
        }

        // Native SF Symbol or Crisp Text Label
        const char *symName = sp->sfSymbol;
        if (sp->action == kActShift) {
            if (_shiftState == 2) symName = "capslock.fill";
            else if (_shiftState == 1) symName = "shift.fill";
            else symName = "shift";
        } else if (sp->action == kActDockToggle) {
            symName = self.dockedMode ? "pip" : "rectangle.bottomthird.inset.filled";
        }

        if (symName) {
            CGFloat symPt = (sp->style == kStyleTopBar) ? round(11.5 * scale) : round(14.5 * scale);
            NSImage *img = baldurSymbolImage([NSString stringWithUTF8String:symName], symPt, NSFontWeightMedium, fg);
            if (img) {
                NSSize isz = img.size;
                NSRect dst = NSMakeRect(round(kr.origin.x + (kr.size.width - isz.width) * 0.5),
                                        round(kr.origin.y + (kr.size.height - isz.height) * 0.5),
                                        isz.width, isz.height);
                [img drawInRect:dst fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
                continue;
            }
        }

        if (sp->label) {
            NSString *txt = [NSString stringWithUTF8String:sp->label];
            if (_layer == 0 && _shiftState > 0 && txt.length == 1) {
                unichar ch = [txt characterAtIndex:0];
                if (ch >= 'a' && ch <= 'z') txt = [txt uppercaseString];
            }
            if (sp->style == kStyleSpace) {
                txt = (_layer == 0) ? @"ABC" : (_layer == 1 ? @"123" : @"#+=");
            }
            CGFloat pt = (sp->style == kStyleTopBar)
                ? round(10.5 * scale)
                : ((txt.length > 1) ? round(11.5 * scale) : round(15.5 * scale));
            NSFont *font = [NSFont systemFontOfSize:pt
                                             weight:(sp->style == kStyleStd ? NSFontWeightRegular : NSFontWeightMedium)];
            NSDictionary *attrs = @{ NSFontAttributeName: font, NSForegroundColorAttributeName: fg };
            NSSize tsz = [txt sizeWithAttributes:attrs];
            CGFloat yOff = (sp->flickLabel != NULL) ? 3.5 * scale : 0.0;
            [txt drawAtPoint:NSMakePoint(kr.origin.x + (kr.size.width - tsz.width) * 0.5,
                                         kr.origin.y + (kr.size.height - tsz.height) * 0.5 + yOff)
              withAttributes:attrs];
        }
    }

    // Bottom floating grabber pill + clean resize chevron + HID connection status dot
    if (!self.dockedMode) {
        NSBezierPath *gp = [NSBezierPath bezierPathWithRoundedRect:_grabberRect xRadius:2.0 yRadius:2.0];
        [[NSColor colorWithWhite:1.0 alpha:0.36] setFill];
        [gp fill];

        NSBezierPath *chev = [NSBezierPath bezierPath];
        chev.lineWidth = 1.25;
        chev.lineCapStyle = NSLineCapStyleRound;
        [chev moveToPoint:NSMakePoint(b.size.width - 13.0, b.size.height - 6.0)];
        [chev lineToPoint:NSMakePoint(b.size.width - 6.0, b.size.height - 13.0)];
        [chev moveToPoint:NSMakePoint(b.size.width - 9.0, b.size.height - 6.0)];
        [chev lineToPoint:NSMakePoint(b.size.width - 6.0, b.size.height - 9.0)];
        [[NSColor colorWithWhite:1.0 alpha:0.30] setStroke];
        [chev stroke];
    }
    NSRect dotR = NSMakeRect(10.0, b.size.height - 9.0, 5.0, 5.0);
    NSColor *dotC = self.hid.connected
        ? [NSColor colorWithSRGBRed:0.20 green:0.84 blue:0.42 alpha:0.85]
        : [NSColor colorWithSRGBRed:0.95 green:0.28 blue:0.24 alpha:0.85];
    [dotC setFill];
    [[NSBezierPath bezierPathWithOvalInRect:dotR] fill];
}

- (void)stopRepeat {
    [_repeatTimer invalidate];
    _repeatTimer = nil;
}

- (void)emitKeySpec:(const KeySpec *)sp useFlick:(BOOL)useFlick {
    if (sp->action != kActNone) {
        switch (sp->action) {
            case kActShift: {
                NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
                if (_shiftState == 1 && (now - _lastShiftTap) < 0.35) _shiftState = 2;
                else if (_shiftState == 0) _shiftState = 1;
                else _shiftState = 0;
                _lastShiftTap = now;
                [self setNeedsDisplay:YES];
                return;
            }
            case kActCtrl:  _ctrlOn = !_ctrlOn; [self setNeedsDisplay:YES]; return;
            case kActAlt:   _altOn  = !_altOn;  [self setNeedsDisplay:YES]; return;
            case kActCmd:   _cmdOn  = !_cmdOn;  [self setNeedsDisplay:YES]; return;
            case kActFn:    _fnOn   = !_fnOn;   [self setNeedsDisplay:YES]; return;
            case kActLayerABC: _layer = 0; [self setNeedsDisplay:YES]; return;
            case kActLayer123: _layer = 1; [self setNeedsDisplay:YES]; return;
            case kActLayerSym: _layer = 2; [self setNeedsDisplay:YES]; return;
            case kActDockToggle:
                if (self.onToggleDockMode) self.onToggleDockMode();
                return;
            case kActGlobe:
                // Switch macOS input source via Ctrl+Space
                [self.hid sendMods:kModCtrl key:0x2C];
                return;
            case kActDismiss:
                if (self.onHideRequested) self.onHideRequested();
                return;
            default:
                return;
        }
    }

    uint8_t hid = (useFlick && sp->flickHid) ? sp->flickHid : sp->hid;
    uint8_t mods = (useFlick && sp->flickHid) ? sp->flickMods : sp->mods;
    if (!useFlick && _shiftState > 0) mods |= kModShift;
    if (_ctrlOn) mods |= kModCtrl;
    if (_altOn)  mods |= kModAlt;
    if (_cmdOn)  mods |= kModCmd;

    [self.hid sendMods:mods key:hid];

    BOOL changed = NO;
    if (_shiftState == 1) { _shiftState = 0; changed = YES; }
    if (_ctrlOn) { _ctrlOn = NO; changed = YES; }
    if (_altOn)  { _altOn  = NO; changed = YES; }
    if (_cmdOn)  { _cmdOn  = NO; changed = YES; }
    if (changed) [self setNeedsDisplay:YES];
}

- (int)hitTestKey:(NSPoint)p {
    for (int i = 0; i < _keyCount; ++i) {
        if (NSPointInRect(p, _keys[i].rect)) return i;
    }
    return -1;
}

- (NSPoint)screenPointForViewPoint:(NSPoint)p {
    NSPoint winPt = [self convertPoint:p toView:nil];
    return [self.window convertPointToScreen:winPt];
}

- (void)handlePressAtPoint:(NSPoint)p screenPoint:(NSPoint)scrPt source:(const char *)src {
    [self buildLayout];
    _downViewPt = p;
    _flickEngaged = NO;

    if (_inputLogCount < 25) {
        _inputLogCount++;
        oskLog("BaldurKeyView: press[%s] pt=(%.1f,%.1f) bounds=(%.0fx%.0f)",
               src, p.x, p.y, self.bounds.size.width, self.bounds.size.height);
    }

    // Bottom-right corner drag resize (floating mode)
    if (!self.dockedMode && NSPointInRect(p, _resizeGripRect)) {
        _resizingWin = YES;
        _dragStartScreen = scrPt;
        _dragStartFrame = self.window.frame;
        return;
    }

    // Bottom grabber bar drag to move floating keyboard
    if (!self.dockedMode && p.y >= self.bounds.size.height - 16.0) {
        _draggingWin = YES;
        _dragStartScreen = scrPt;
        _dragStartFrame = self.window.frame;
        return;
    }

    int idx = [self hitTestKey:p];
    if (idx < 0) {
        if (!self.dockedMode) {
            _draggingWin = YES;
            _dragStartScreen = scrPt;
            _dragStartFrame = self.window.frame;
        }
        return;
    }

    _pressedIdx = idx;
    [self setNeedsDisplay:YES];

    const KeySpec sp = _keys[idx].spec;
    // Repeatable keys (Backspace, Arrows) fire immediately & repeat while held
    if (sp.repeatable) {
        [self emitKeySpec:&sp useFlick:NO];
        [self stopRepeat];
        __weak typeof(self) weakSelf = self;
        _repeatTimer = [NSTimer scheduledTimerWithTimeInterval:0.32 repeats:NO block:^(NSTimer *t) {
            (void)t;
            BaldurGlassKeyView *s = weakSelf;
            if (!s || s->_pressedIdx != idx) return;
            s->_repeatTimer = [NSTimer scheduledTimerWithTimeInterval:0.07 repeats:YES block:^(NSTimer *t2) {
                (void)t2;
                BaldurGlassKeyView *s2 = weakSelf;
                if (!s2 || s2->_pressedIdx != idx) { [t2 invalidate]; return; }
                [s2 emitKeySpec:&sp useFlick:NO];
            }];
        }];
    }
}

- (void)handleMoveAtPoint:(NSPoint)p screenPoint:(NSPoint)scrPt {
    if (_resizingWin) {
        CGFloat dx = scrPt.x - _dragStartScreen.x;
        CGFloat dy = _dragStartScreen.y - scrPt.y;
        NSScreen *scr = [NSScreen mainScreen];
        NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
        CGFloat newW = round(MAX(340.0, MIN(vf.size.width - 16.0, _dragStartFrame.size.width + dx)));
        CGFloat newH = round(MAX(205.0, MIN(400.0, _dragStartFrame.size.height + dy)));
        CGFloat newY = NSMaxY(_dragStartFrame) - newH;
        [self.window setFrame:NSMakeRect(_dragStartFrame.origin.x, newY, newW, newH) display:YES];
        if (self.onUserResized) self.onUserResized(NSMakeSize(newW, newH));
        return;
    }
    if (_draggingWin) {
        CGFloat dx = scrPt.x - _dragStartScreen.x;
        CGFloat dy = scrPt.y - _dragStartScreen.y;
        [self.window setFrameOrigin:NSMakePoint(_dragStartFrame.origin.x + dx, _dragStartFrame.origin.y + dy)];
        return;
    }

    if (_pressedIdx >= 0 && _pressedIdx < _keyCount) {
        CGFloat dy = p.y - _downViewPt.y;
        CGFloat dx = fabs(p.x - _downViewPt.x);
        const KeySpec *sp = &_keys[_pressedIdx].spec;

        // iPadOS Key Flick: downward swipe >= 13pt triggers top-left secondary glyph!
        if (sp->flickLabel != NULL) {
            BOOL wantFlick = (dy >= 13.0 && dy > dx * 1.1);
            if (wantFlick != _flickEngaged) {
                _flickEngaged = wantFlick;
                [self setNeedsDisplay:YES];
            }
        } else if (!self.dockedMode && sp->style == kStyleTopBar && (dx > 12.0 || fabs(dy) > 12.0)) {
            _pressedIdx = -1;
            [self stopRepeat];
            _draggingWin = YES;
            _dragStartScreen = scrPt;
            _dragStartFrame = self.window.frame;
            [self setNeedsDisplay:YES];
        }
    }
}

- (void)handleRelease {
    [self stopRepeat];
    if (_resizingWin) { _resizingWin = NO; return; }
    if (_draggingWin) { _draggingWin = NO; return; }

    if (_pressedIdx >= 0 && _pressedIdx < _keyCount) {
        const KeySpec sp = _keys[_pressedIdx].spec;
        BOOL useFlick = _flickEngaged;
        _pressedIdx = -1;
        _flickEngaged = NO;
        [self setNeedsDisplay:YES];
        if (!sp.repeatable) {
            [self emitKeySpec:&sp useFlick:useFlick];
        }
    }
}

// Direct-Touch handler invoked by BaldurDirectTouchGR (with coalesced fast-tap recovery!)
- (void)handleDirectTouchEvent:(NSEvent *)event phase:(NSTouchPhase)phase {
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSSet<NSTouch *> *touches = [event touchesMatchingPhase:phase inView:self];
    NSTouch *t = [touches anyObject];
    if (!t) return;
    NSPoint p = [t locationInView:self];
    NSPoint scrPt = [self screenPointForViewPoint:p];

    if (phase == NSTouchPhaseBegan) {
        _activeTouchId = t.identity;
        [self handlePressAtPoint:p screenPoint:scrPt source:"directGR"];
    } else if (phase == NSTouchPhaseMoved) {
        if (!_activeTouchId) {
            _activeTouchId = t.identity;
            [self handlePressAtPoint:p screenPoint:scrPt source:"directGR-move"];
        }
        if ([t.identity isEqual:_activeTouchId]) {
            [self handleMoveAtPoint:p screenPoint:scrPt];
        }
    } else if (phase == NSTouchPhaseEnded) {
        // Recover very fast taps where AppKit coalesced .began + .ended into one .ended event
        if (!_activeTouchId && _pressedIdx < 0 && !_draggingWin && !_resizingWin) {
            [self handlePressAtPoint:p screenPoint:scrPt source:"directGR-end"];
        }
        if (!_activeTouchId || [t.identity isEqual:_activeTouchId]) {
            _activeTouchId = nil;
            [self handleRelease];
        }
    } else if (phase == NSTouchPhaseCancelled) {
        _activeTouchId = nil;
        [self stopRepeat];
        _resizingWin = NO;
        _draggingWin = NO;
        _pressedIdx = -1;
        _flickEngaged = NO;
        [self setNeedsDisplay:YES];
    }
}

// Mouse fallback (deduplicated against direct touch within 180 ms)
- (void)mouseDown:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    [self handlePressAtPoint:p screenPoint:[NSEvent mouseLocation] source:"mouse"];
}

- (void)mouseDragged:(NSEvent *)event {
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    [self handleMoveAtPoint:p screenPoint:[NSEvent mouseLocation]];
}

- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    [self handleRelease];
}
@end

// -----------------------------------------------------------------------------
// Liquid Glass Floating Pill Button (Summon Keyboard)
// -----------------------------------------------------------------------------
@interface BaldurGlassPillView : NSView
@property (nonatomic, copy) void (^onTap)(void);
@end

@implementation BaldurGlassPillView {
    NSPoint _startScreen, _winStart;
    BOOL _moved;
    NSTimeInterval _lastDirectTouchTime;
}
- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.allowedTouchTypes = NSTouchTypeMaskDirect;
    }
    return self;
}
- (BOOL)isOpaque { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, b.size.height * 0.5, 0.74, 0.28);

    NSImage *img = baldurSymbolImage(@"keyboard", 18.0, NSFontWeightMedium, [NSColor colorWithWhite:0.99 alpha:0.96]);
    if (img) {
        NSSize sz = img.size;
        NSRect dst = NSMakeRect(round((b.size.width - sz.width) * 0.5),
                                round((b.size.height - sz.height) * 0.5),
                                sz.width, sz.height);
        [img drawInRect:dst fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
    }
}

- (void)touchesBeganWithEvent:(NSEvent *)event {
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSTouch *t = [[event touchesMatchingPhase:NSTouchPhaseBegan inView:self] anyObject];
    if (!t) return;
    NSPoint p = [t locationInView:self];
    _startScreen = [self.window convertPointToScreen:[self convertPoint:p toView:nil]];
    _winStart = self.window.frame.origin;
    _moved = NO;
}

- (void)touchesMovedWithEvent:(NSEvent *)event {
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    NSTouch *t = [[event touchesMatchingPhase:NSTouchPhaseMoved inView:self] anyObject];
    if (!t) return;
    NSPoint p = [t locationInView:self];
    NSPoint cur = [self.window convertPointToScreen:[self convertPoint:p toView:nil]];
    CGFloat dx = cur.x - _startScreen.x, dy = cur.y - _startScreen.y;
    if (fabs(dx) > 6.0 || fabs(dy) > 6.0) _moved = YES;
    if (_moved) [self.window setFrameOrigin:NSMakePoint(_winStart.x + dx, _winStart.y + dy)];
}

- (void)touchesEndedWithEvent:(NSEvent *)event {
    (void)event;
    _lastDirectTouchTime = [NSDate timeIntervalSinceReferenceDate];
    if (!_moved && self.onTap) self.onTap();
}

- (void)mouseDown:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    _startScreen = [NSEvent mouseLocation];
    _winStart = self.window.frame.origin;
    _moved = NO;
}

- (void)mouseDragged:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    NSPoint cur = [NSEvent mouseLocation];
    CGFloat dx = cur.x - _startScreen.x, dy = cur.y - _startScreen.y;
    if (fabs(dx) > 6.0 || fabs(dy) > 6.0) _moved = YES;
    if (_moved) [self.window setFrameOrigin:NSMakePoint(_winStart.x + dx, _winStart.y + dy)];
}

- (void)mouseUp:(NSEvent *)event {
    (void)event;
    if (([NSDate timeIntervalSinceReferenceDate] - _lastDirectTouchTime) < 0.18) return;
    if (!_moved && self.onTap) self.onTap();
}
@end

// -----------------------------------------------------------------------------
// Physical USB / Bluetooth External Keyboard Monitor (IOHIDManager)
// Excludes BaldurVirtualKbdHID (0x0627:0x0001), BaldurVkbdCtrlHID (0x1af4:0x4b42),
// BaldurButtonsHID (0x1af4:0x5042), styluses, and composite mouse macro endpoints.
// -----------------------------------------------------------------------------
@interface BaldurExtKbdMonitor : NSObject
@property (nonatomic, readonly) BOOL externalKeyboardConnected;
@property (nonatomic, readonly, copy) NSString *externalKeyboardName;
@property (nonatomic, copy) void (^onStateChanged)(BOOL connected, NSString *name);
- (void)start;
- (void)scheduleRescan;
@end

@implementation BaldurExtKbdMonitor {
    IOHIDManagerRef _mgr;
    BOOL _connected;
    NSString *_name;
    uint64_t _rescanGen;
}

- (BOOL)externalKeyboardConnected { return _connected; }
- (NSString *)externalKeyboardName { return _name; }

static uint32_t baldurHidUIntProp(IOHIDDeviceRef dev, CFStringRef key) {
    CFTypeRef v = IOHIDDeviceGetProperty(dev, key);
    if (!v || CFGetTypeID(v) != CFNumberGetTypeID()) return 0;
    int64_t n = 0;
    CFNumberGetValue((CFNumberRef)v, kCFNumberSInt64Type, &n);
    return (n > 0) ? (uint32_t)n : 0u;
}

static int baldurHidBootProtocol(IOHIDDeviceRef dev) {
    CFTypeRef v = IOHIDDeviceGetProperty(dev, CFSTR("BootProtocol"));
    if (v && CFGetTypeID(v) == CFNumberGetTypeID()) {
        int n = -1;
        if (CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n)) return n;
    }
    io_service_t svc = IOHIDDeviceGetService(dev);
    if (svc != IO_OBJECT_NULL) {
        CFTypeRef bp = IORegistryEntrySearchCFProperty(svc, kIOServicePlane, CFSTR("bInterfaceProtocol"),
                                                       kCFAllocatorDefault,
                                                       kIORegistryIterateRecursively | kIORegistryIterateParents);
        if (bp) {
            int n = -1;
            if (CFGetTypeID(bp) == CFNumberGetTypeID()) {
                CFNumberGetValue((CFNumberRef)bp, kCFNumberIntType, &n);
            }
            CFRelease(bp);
            return n;
        }
    }
    return -1;
}

static NSString *baldurHidStrProp(IOHIDDeviceRef dev, CFStringRef key) {
    CFTypeRef v = IOHIDDeviceGetProperty(dev, key);
    if (!v || CFGetTypeID(v) != CFStringGetTypeID()) return nil;
    return (__bridge NSString *)v;
}

static void onExtKbdMatched(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef dev) {
    (void)res; (void)sender; (void)dev;
    [(__bridge BaldurExtKbdMonitor *)ctx scheduleRescan];
}

static void onExtKbdRemoved(void *ctx, IOReturn res, void *sender, IOHIDDeviceRef dev) {
    (void)res; (void)sender; (void)dev;
    [(__bridge BaldurExtKbdMonitor *)ctx scheduleRescan];
}

// 250ms coalesced debounce so composite gaming mice (e.g. MCHOSE A7 V2 Pro) finish
// registering both keyboard & mouse siblings on the same LocationID before classification.
- (void)scheduleRescan {
    uint64_t gen = ++_rescanGen;
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(250 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurExtKbdMonitor *s = weakSelf;
        if (!s || s->_rescanGen != gen) return;
        [s rescan];
    });
}

- (void)rescan {
    if (!_mgr) return;
    CFSetRef set = IOHIDManagerCopyDevices(_mgr);
    NSMutableSet<NSNumber *> *mouseLocations = [NSMutableSet set];
    NSMutableArray *allDevs = [NSMutableArray array];

    if (set) {
        CFIndex n = CFSetGetCount(set);
        if (n > 0) {
            const void **vals = (const void **)calloc((size_t)n, sizeof(void *));
            if (vals) {
                CFSetGetValues(set, vals);
                for (CFIndex i = 0; i < n; ++i) {
                    IOHIDDeviceRef d = (IOHIDDeviceRef)vals[i];
                    [allDevs addObject:(__bridge id)d];
                    uint32_t up = baldurHidUIntProp(d, CFSTR(kIOHIDPrimaryUsagePageKey));
                    uint32_t us = baldurHidUIntProp(d, CFSTR(kIOHIDPrimaryUsageKey));
                    if (up == kBaldurHidPageGenericDesktop && us == kBaldurHidUsageMouse) {
                        uint32_t loc = baldurHidUIntProp(d, CFSTR(kIOHIDLocationIDKey));
                        if (loc != 0) [mouseLocations addObject:@(loc)];
                    }
                }
                free(vals);
            }
        }
        CFRelease(set);
    }

    BOOL found = NO;
    NSString *foundName = nil;
    for (id obj in allDevs) {
        IOHIDDeviceRef d = (__bridge IOHIDDeviceRef)obj;
        uint32_t up = baldurHidUIntProp(d, CFSTR(kIOHIDPrimaryUsagePageKey));
        uint32_t us = baldurHidUIntProp(d, CFSTR(kIOHIDPrimaryUsageKey));
        if (up != kBaldurHidPageGenericDesktop || us != kBaldurHidUsageKeyboard) continue;

        uint32_t loc = baldurHidUIntProp(d, CFSTR(kIOHIDLocationIDKey));
        NSString *transport = baldurHidStrProp(d, CFSTR(kIOHIDTransportKey));
        NSString *product   = baldurHidStrProp(d, CFSTR(kIOHIDProductKey));
        NSString *serial    = baldurHidStrProp(d, CFSTR(kIOHIDSerialNumberKey));

        BaldurHidKeyboardInfo info;
        memset(&info, 0, sizeof(info));
        info.vendorId = baldurHidUIntProp(d, CFSTR(kIOHIDVendorIDKey));
        info.productId = baldurHidUIntProp(d, CFSTR(kIOHIDProductIDKey));
        info.primaryUsagePage = up;
        info.primaryUsage = us;
        info.bootProtocol = baldurHidBootProtocol(d);
        info.hasMouseSiblingOnSameLocation = (loc != 0 && [mouseLocations containsObject:@(loc)]) ? true : false;
        info.transport = transport ? transport.UTF8String : NULL;
        info.product   = product   ? product.UTF8String   : NULL;
        info.serial    = serial    ? serial.UTF8String    : NULL;

        if (baldur_is_physical_external_keyboard(&info)) {
            found = YES;
            foundName = product.length ? product : @"External Keyboard";
            break;
        }
    }

    BOOL changed = (found != _connected) || (found && ![foundName isEqualToString:_name]);
    _connected = found;
    _name = found ? [foundName copy] : nil;
    if (changed) {
        oskLog("BaldurExtKbdMonitor: connected=%d name=%s", (int)_connected,
               _name ? _name.UTF8String : "none");
        if (self.onStateChanged) self.onStateChanged(_connected, _name);
    }
}

- (void)start {
    _mgr = IOHIDManagerCreate(kCFAllocatorDefault, kIOHIDOptionsTypeNone);
    if (!_mgr) return;
    NSArray *matching = @[
        @{ @(kIOHIDDeviceUsagePageKey): @(kBaldurHidPageGenericDesktop),
           @(kIOHIDDeviceUsageKey):     @(kBaldurHidUsageKeyboard) },
        @{ @(kIOHIDDeviceUsagePageKey): @(kBaldurHidPageGenericDesktop),
           @(kIOHIDDeviceUsageKey):     @(kBaldurHidUsageMouse) },
    ];
    IOHIDManagerSetDeviceMatchingMultiple(_mgr, (__bridge CFArrayRef)matching);
    IOHIDManagerRegisterDeviceMatchingCallback(_mgr, onExtKbdMatched, (__bridge void *)self);
    IOHIDManagerRegisterDeviceRemovalCallback(_mgr, onExtKbdRemoved, (__bridge void *)self);
    IOHIDManagerScheduleWithRunLoop(_mgr, CFRunLoopGetMain(), kCFRunLoopCommonModes);
    IOHIDManagerOpen(_mgr, kIOHIDOptionsTypeNone);
    [self rescan];
}
@end

// -----------------------------------------------------------------------------
// On-Demand Dynamic Volume Key Swap Event Tap (enabled ONLY at 180°/270° if
// BaldurButtons kernel property baldur-volume-swap is unsupported -> 0% idle CPU)
// -----------------------------------------------------------------------------
static const int64_t kBaldurVolSwapTag = 0x42414C44LL;

static CGEventRef baldurVolSwapTapCallback(CGEventTapProxy proxy, CGEventType type,
                                           CGEventRef event, void *refcon) {
    CFMachPortRef *tapSlot = (CFMachPortRef *)refcon;
    if (type == kCGEventTapDisabledByTimeout || type == kCGEventTapDisabledByUserInput) {
        if (tapSlot && *tapSlot) CGEventTapEnable(*tapSlot, true);
        return event;
    }
    if ((int)type != NX_SYSDEFINED || !event) return event;
    if (CGEventGetIntegerValueField(event, kCGEventSourceUserData) == kBaldurVolSwapTag) {
        return event;
    }
    @autoreleasepool {
        NSEvent *ne = [NSEvent eventWithCGEvent:event];
        if (!ne || ne.type != NSEventTypeSystemDefined || ne.subtype != 8) return event;
        NSInteger d1 = ne.data1;
        int keyCode = (int)((d1 & 0xFFFF0000) >> 16);
        int swappedCode = -1;
        if (keyCode == NX_KEYTYPE_SOUND_UP) swappedCode = NX_KEYTYPE_SOUND_DOWN;
        else if (keyCode == NX_KEYTYPE_SOUND_DOWN) swappedCode = NX_KEYTYPE_SOUND_UP;
        if (swappedCode < 0) return event;

        NSInteger newD1 = (d1 & 0x0000FFFF) | ((NSInteger)swappedCode << 16);
        NSEvent *rep = [NSEvent otherEventWithType:NSEventTypeSystemDefined
                                          location:ne.locationInWindow
                                     modifierFlags:ne.modifierFlags
                                         timestamp:ne.timestamp
                                      windowNumber:ne.windowNumber
                                           context:nil
                                           subtype:ne.subtype
                                             data1:newD1
                                             data2:ne.data2];
        CGEventRef cg = rep.CGEvent;
        if (cg) {
            CGEventRef copy = CGEventCreateCopy(cg);
            if (copy) {
                CGEventSetIntegerValueField(copy, kCGEventSourceUserData, kBaldurVolSwapTag);
                CGEventTapPostEvent(proxy, copy);
                CFRelease(copy);
                return NULL;
            }
        }
    }
    return event;
}

// -----------------------------------------------------------------------------
// Liquid Glass Volume OSD & OPPO-Style Capsule Rotation HUD
// -----------------------------------------------------------------------------
@interface BaldurVolOsdView : NSView
@property (nonatomic, assign) int levelPct;
@property (nonatomic, copy) NSString *subtitle;
@end

@implementation BaldurVolOsdView
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, 22.0, 0.72, 0.24);

    NSString *sym = (_levelPct <= 0) ? @"speaker.slash.fill" : (_levelPct < 40 ? @"speaker.wave.1.fill" : @"speaker.wave.3.fill");
    NSImage *icon = baldurSymbolImage(sym, 19.0, NSFontWeightMedium, [NSColor whiteColor]);
    if (icon) {
        NSSize isz = icon.size;
        [icon drawInRect:NSMakeRect(16.0, round((b.size.height - isz.height) * 0.5), isz.width, isz.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    CGFloat barX = 48.0, barW = b.size.width - 64.0, barY = 18.0, barH = 8.0;
    NSBezierPath *track = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(barX, barY, barW, barH) xRadius:4.0 yRadius:4.0];
    [[NSColor colorWithWhite:1.0 alpha:0.22] setFill];
    [track fill];

    CGFloat fillW = barW * MAX(0.0, MIN(1.0, (CGFloat)_levelPct / 100.0));
    if (fillW > 1.0) {
        NSBezierPath *fill = [NSBezierPath bezierPathWithRoundedRect:NSMakeRect(barX, barY, fillW, barH) xRadius:4.0 yRadius:4.0];
        [baldurAccentBlue() setFill];
        [fill fill];
    }

    NSString *sub = _subtitle ?: [NSString stringWithFormat:@"Volume %d%%", _levelPct];
    NSDictionary *sa = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.0 weight:NSFontWeightMedium],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.84],
    };
    [sub drawAtPoint:NSMakePoint(barX, barY + barH + 6.0) withAttributes:sa];
}
@end

// OPPO Pad Mini Liquid Glass Rotation HUD Capsule (330x62, 40x40 white circle + blue symbol)
@interface BaldurRotHudView : NSView
@property (nonatomic, copy) NSString *symbolName;
@property (nonatomic, copy) NSString *titleText;
@property (nonatomic, copy) NSString *subtitleText;
@end

@implementation BaldurRotHudView
- (BOOL)isFlipped { return YES; }
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    baldurDrawGlassCard(b, b.size.height * 0.5, 0.56, 0.28);

    // Crisp 40x40 white circular badge with iOS blue SF Symbol
    CGFloat badgeD = 40.0;
    NSRect badgeR = NSMakeRect(12.0, round((b.size.height - badgeD) * 0.5), badgeD, badgeD);
    NSBezierPath *bp = [NSBezierPath bezierPathWithOvalInRect:badgeR];
    [[NSColor whiteColor] setFill];
    [bp fill];

    NSImage *icon = baldurSymbolImage(_symbolName ?: @"rectangle.portrait.rotate", 18.0, NSFontWeightSemibold,
                                      baldurAccentBlue());
    if (icon) {
        NSSize isz = icon.size;
        [icon drawInRect:NSMakeRect(round(NSMidX(badgeR) - isz.width * 0.5),
                                    round(NSMidY(badgeR) - isz.height * 0.5),
                                    isz.width, isz.height)
                fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0 respectFlipped:YES hints:nil];
    }

    CGFloat tx = NSMaxX(badgeR) + 12.0;
    NSDictionary *ta = @{
        NSFontAttributeName: [NSFont systemFontOfSize:14.0 weight:NSFontWeightSemibold],
        NSForegroundColorAttributeName: [NSColor whiteColor],
    };
    NSDictionary *sa = @{
        NSFontAttributeName: [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular],
        NSForegroundColorAttributeName: [NSColor colorWithWhite:1.0 alpha:0.80],
    };
    [_titleText ?: @"" drawAtPoint:NSMakePoint(tx, 12.0) withAttributes:ta];
    [_subtitleText ?: @"" drawAtPoint:NSMakePoint(tx, 33.0) withAttributes:sa];
}
@end

// -----------------------------------------------------------------------------
// App Controller (Liquid Glass Control Center + OSK + Lock Screen + HUD + Vol)
// -----------------------------------------------------------------------------
@interface BaldurOskApp : NSObject <NSApplicationDelegate, BaldurControlCenterDelegate>
@end

@implementation BaldurOskApp {
    BaldurHidKbd *_hid;
    BaldurExtKbdMonitor *_extKbdMonitor;
    BaldurUnlockStore *_unlockStore;
    BaldurLockScreenController *_lockScreen;
    BaldurUnlockSetupController *_unlockSetup;
    BaldurControlCenterController *_controlCenter;
    BaldurTrackpadOverlayController *_trackpadOverlay;

    NSPanel *_kbdPanel;
    NSVisualEffectView *_kbdGlass;
    BaldurGlassKeyView *_kbdView;
    NSPanel *_pillPanel;
    NSVisualEffectView *_pillGlass;

    dispatch_queue_t _axQueue;
    volatile int32_t _axBusy;

    NSPanel *_volPanel;
    NSVisualEffectView *_volGlass;
    BaldurVolOsdView *_volView;
    NSTimer *_volHideTimer;

    NSPanel *_rotHudPanel;
    NSVisualEffectView *_rotHudGlass;
    BaldurRotHudView *_rotHudView;
    NSTimer *_rotHudTimer;

    NSWindow *_rotFadeWin;
    NSStatusItem *_statusItem;

    BOOL _visible;
    BOOL _docked;
    BOOL _trackpadMode;
    BOOL _rotLocked;
    BOOL _autoPopupEnabled;
    BOOL _hideOskOnExternalKbd;
    BOOL _dynamicVolumeKeys;
    BOOL _rotationFadeAnim;
    BOOL _autoShown;
    BOOL _userDismissedThisFocus;
    int _nonTextTicks;
    NSString *_lastTextFocusSig;
    int _axTrustedLogged;
    BOOL _displayAsleep;
    BOOL _systemScreenLocked;
    BOOL _wasSecureInput;
    NSTimeInterval _lastWakeTime;
    int _lastRotDeg;
    CGFloat _floatW, _floatH;
    int _targetScalePct;
    int _targetRefreshHz;
    BOOL _applyingDisplayMode;

    double _trackingSpeed;
    double _scrollSpeed;
    BOOL _naturalScroll;
    BOOL _tapToClick;
    BOOL _twoFingerRightClick;
    BOOL _tapDrag;

    uint32_t _lastPowerShort;
    BOOL _pwrInitDone;
    uint32_t _lastVolUp;
    uint32_t _lastVolDn;
    BOOL _volInitDone;
    int _volPct;
    io_service_t _buttonsSvc;
    BOOL _kernelVolSwapActive;
    CFMachPortRef _volSwapTap;
    CFRunLoopSourceRef _volSwapTapSrc;
}

- (BOOL)readRotationLockedPref {
    CFPropertyListRef v = CFPreferencesCopyAppValue(CFSTR("Locked"), CFSTR("org.baldur.sm8750-rotated"));
    BOOL locked = NO;
    if (v) {
        if (CFGetTypeID(v) == CFBooleanGetTypeID()) locked = CFBooleanGetValue((CFBooleanRef)v);
        else if (CFGetTypeID(v) == CFNumberGetTypeID()) {
            int n = 0;
            CFNumberGetValue((CFNumberRef)v, kCFNumberIntType, &n);
            locked = (n != 0);
        }
        CFRelease(v);
    }
    return locked;
}

- (void)writeRotationLockedPref:(BOOL)locked {
    _rotLocked = locked;
    CFPreferencesSetAppValue(CFSTR("Locked"), locked ? kCFBooleanTrue : kCFBooleanFalse, CFSTR("org.baldur.sm8750-rotated"));
    CFPreferencesAppSynchronize(CFSTR("org.baldur.sm8750-rotated"));
    notify_post("org.baldur.sm8750-rotated.prefs");
    [self refreshControlCenter];
}

- (void)updateStatusBarIcon {
    if (!_statusItem.button) return;
    NSString *sym = _trackpadMode ? @"rectangle.and.hand.point.up.left.filled" : @"hand.point.up.left.fill";
    NSImage *icon = baldurSymbolImage(sym, 14.0, NSFontWeightMedium, nil);
    if (icon) {
        icon.template = YES;
        _statusItem.button.image = icon;
    } else {
        _statusItem.button.title = @"\xE2\x8C\xA8";
    }
}

- (BaldurControlCenterState *)snapshotControlCenterState {
    BaldurControlCenterState *st = [[BaldurControlCenterState alloc] init];
    st.trackpadMode = _trackpadMode;
    st.oskVisible = _visible;
    st.oskDocked = _docked;
    st.autoPopupEnabled = _autoPopupEnabled;
    st.hideOskOnExternalKbd = _hideOskOnExternalKbd;
    st.externalKbdConnected = _extKbdMonitor.externalKeyboardConnected;
    st.externalKbdName = _extKbdMonitor.externalKeyboardName;

    st.unlockEnabled = _unlockStore.enabled;
    st.unlockConfigured = _unlockStore.hasConfiguredUnlock;
    st.unlockSubtitle = [_unlockStore summarySubtitle];

    st.trackingSpeed = _trackingSpeed;
    st.scrollSpeed = _scrollSpeed;
    st.naturalScroll = _naturalScroll;
    st.tapToClick = _tapToClick;
    st.twoFingerRightClick = _twoFingerRightClick;
    st.tapDrag = _tapDrag;

    st.rotationLocked = _rotLocked;
    st.currentRotDeg = _lastRotDeg;
    st.dynamicVolumeKeys = _dynamicVolumeKeys;
    st.rotationFadeAnim = _rotationFadeAnim;

    st.currentRefreshHz = (int)llround(baldurCurrentRefreshRateHz());
    st.supportedRefreshRates = baldurSupportedRefreshRates();
    st.currentScalePct = _targetScalePct;
    // Live kernel panel Hz, battery temp/W, external power & bypass state
    int liveHz = 0; size_t sz = sizeof(liveHz);
    if (sysctlbyname("hw.unixnu_panel_hz", &liveHz, &sz, NULL, 0) == 0 && liveHz > 0) st.livePanelHz = liveHz;
    int hold = 0; sz = sizeof(hold);
    if (sysctlbyname("kern.unixnu_charge_hold", &hold, &sz, NULL, 0) == 0) st.bypassPower = (hold != 0);
    io_service_t batt = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    if (batt) {
        CFNumberRef vRef = (CFNumberRef)IORegistryEntryCreateCFProperty(batt, CFSTR("Voltage"), kCFAllocatorDefault, 0);
        CFNumberRef aRef = (CFNumberRef)IORegistryEntryCreateCFProperty(batt, CFSTR("InstantAmperage"), kCFAllocatorDefault, 0);
        CFNumberRef tRef = (CFNumberRef)IORegistryEntryCreateCFProperty(batt, CFSTR("Temperature"), kCFAllocatorDefault, 0);
        CFBooleanRef eRef = (CFBooleanRef)IORegistryEntryCreateCFProperty(batt, CFSTR("ExternalConnected"), kCFAllocatorDefault, 0);
        int64_t mv = 0, ma = 0, temp = 0;
        if (vRef && CFGetTypeID(vRef) == CFNumberGetTypeID()) CFNumberGetValue(vRef, kCFNumberSInt64Type, &mv);
        if (aRef && CFGetTypeID(aRef) == CFNumberGetTypeID()) CFNumberGetValue(aRef, kCFNumberSInt64Type, &ma);
        if (tRef && CFGetTypeID(tRef) == CFNumberGetTypeID()) CFNumberGetValue(tRef, kCFNumberSInt64Type, &temp);
        if (eRef && CFGetTypeID(eRef) == CFBooleanGetTypeID()) st.externalPower = CFBooleanGetValue(eRef) ? YES : NO;
        if (temp > 0) st.battTempC = (double)temp / 100.0;
        if (mv > 0) st.battWatts = ((double)mv * (double)ma) / 1000000.0;
        if (vRef) CFRelease(vRef);
        if (aRef) CFRelease(aRef);
        if (tRef) CFRelease(tRef);
        if (eRef) CFRelease(eRef);
        IOObjectRelease(batt);
    }
    return st;
}

- (void)refreshControlCenter {
    if (_controlCenter.visible) {
        [_controlCenter refreshState:[self snapshotControlCenterState]];
    }
}

- (void)statusBarClicked:(id)sender {
    (void)sender;
    if (_lockScreen.locked) return;
    _rotLocked = [self readRotationLockedPref];
    _lastRotDeg = baldurCurrentDisplayRotationDeg();
    [_controlCenter toggleFromStatusButton:_statusItem.button withState:[self snapshotControlCenterState]];
}

// -----------------------------------------------------------------------------
// Dynamic Volume Keys Alignment (0/90 -> normal, 180/270 -> swapped)
// Tries kernel BaldurButtons property first, falls back to on-demand CGEventTap.
// -----------------------------------------------------------------------------
- (void)disableVolumeSwapTap {
    if (_volSwapTap) {
        CGEventTapEnable(_volSwapTap, false);
        if (_volSwapTapSrc) {
            CFRunLoopRemoveSource(CFRunLoopGetMain(), _volSwapTapSrc, kCFRunLoopCommonModes);
            CFRelease(_volSwapTapSrc);
            _volSwapTapSrc = NULL;
        }
        CFMachPortInvalidate(_volSwapTap);
        CFRelease(_volSwapTap);
        _volSwapTap = NULL;
    }
}

- (void)enableVolumeSwapTap {
    if (_volSwapTap) {
        CGEventTapEnable(_volSwapTap, true);
        return;
    }
    CGEventMask mask = CGEventMaskBit(NX_SYSDEFINED);
    _volSwapTap = CGEventTapCreate(kCGHIDEventTap, kCGHeadInsertEventTap, kCGEventTapOptionDefault,
                                   mask, baldurVolSwapTapCallback, &_volSwapTap);
    if (_volSwapTap) {
        _volSwapTapSrc = CFMachPortCreateRunLoopSource(kCFAllocatorDefault, _volSwapTap, 0);
        if (_volSwapTapSrc) {
            CFRunLoopAddSource(CFRunLoopGetMain(), _volSwapTapSrc, kCFRunLoopCommonModes);
            CGEventTapEnable(_volSwapTap, true);
            oskLog("baldur-osk: Dynamic Volume Key CGEventTap enabled (rot=%d)", _lastRotDeg);
        }
    }
}

- (void)syncDynamicVolumeKeys {
    if (getuid() == 0) return;
    BOOL wantSwap = baldur_should_swap_volume_keys(_lastRotDeg, _dynamicVolumeKeys ? true : false) ? YES : NO;

    if (!_buttonsSvc) {
        _buttonsSvc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("BaldurButtons"));
    }
    _kernelVolSwapActive = NO;
    if (_buttonsSvc) {
        NSNumber *val = @(wantSwap ? 1 : 0);
        IOReturn rc = IORegistryEntrySetCFProperty(_buttonsSvc, CFSTR("baldur-volume-swap"), (__bridge CFNumberRef)val);
        if (rc == kIOReturnSuccess) {
            _kernelVolSwapActive = YES;
        }
    }

    if (_kernelVolSwapActive || !wantSwap) {
        [self disableVolumeSwapTap];
    } else {
        [self enableVolumeSwapTap];
    }
    oskLog("baldur-osk: syncDynamicVolumeKeys rot=%d dyn=%d wantSwap=%d kernel=%d tap=%d",
           _lastRotDeg, (int)_dynamicVolumeKeys, (int)wantSwap, (int)_kernelVolSwapActive, (int)(_volSwapTap != NULL));
}

// -----------------------------------------------------------------------------
// Liquid Glass Rotation HUD (bottom-center capsule, 0% idle CPU when closed)
// -----------------------------------------------------------------------------
- (void)showRotationHud:(NSString *)title subtitle:(NSString *)subtitle symbol:(NSString *)symbol {
    if (getuid() == 0 || _lockScreen.locked) return;
    if (!_rotHudPanel) {
        NSVisualEffectView *rg = nil;
        _rotHudPanel = baldurMakeGlassPanel(NSMakeRect(0, 0, 330, 62), 31.0, NO, &rg);
        _rotHudGlass = rg;
        _rotHudPanel.level = NSPopUpMenuWindowLevel + 2;
        _rotHudView = [[BaldurRotHudView alloc] initWithFrame:rg.bounds];
        _rotHudView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [rg addSubview:_rotHudView];
    }
    _rotHudView.symbolName = symbol;
    _rotHudView.titleText = title;
    _rotHudView.subtitleText = subtitle;
    [_rotHudView setNeedsDisplay:YES];

    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
    CGFloat w = MIN(336.0, vf.size.width - 28.0), h = 62.0;
    // Bottom-center pill above Dock matching OPPO Pad Mini Liquid Glass HUD
    [_rotHudPanel setFrame:NSMakeRect(round(vf.origin.x + (vf.size.width - w) * 0.5),
                                      round(vf.origin.y + 42.0), w, h)
                   display:YES];
    _rotHudGlass.state = NSVisualEffectStateActive;
    _rotHudPanel.alphaValue = 0.0;
    [_rotHudPanel orderFrontRegardless];
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.16;
        self->_rotHudPanel.animator.alphaValue = 1.0;
    } completionHandler:nil];

    [_rotHudTimer invalidate];
    __weak typeof(self) weakSelf = self;
    _rotHudTimer = [NSTimer scheduledTimerWithTimeInterval:1.8 repeats:NO block:^(NSTimer *t) {
        (void)t;
        BaldurOskApp *s = weakSelf;
        if (!s || !s->_rotHudPanel) return;
        [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
            ctx.duration = 0.24;
            s->_rotHudPanel.animator.alphaValue = 0.0;
        } completionHandler:^{
            if (s->_rotHudPanel.alphaValue < 0.05) {
                s->_rotHudGlass.state = NSVisualEffectStateInactive;
                [s->_rotHudPanel orderOut:nil];
            }
        }];
    }];
}

// Transient dark fade veil during manual screen rotation (NO NSVisualEffectView, destroyed after ~380ms)
- (void)performRotationToDeg:(int)deg {
    if (deg != 0 && deg != 90 && deg != 180 && deg != 270) return;
    [self writeRotationLockedPref:YES];

    void (^launchRotate)(void) = ^{
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSTask *t = [[NSTask alloc] init];
            t.executableURL = [NSURL fileURLWithPath:@"/opt/baldur/libexec/sm8750-rotated"];
            t.arguments = @[ @"--set", [NSString stringWithFormat:@"%d", deg], @"--touch" ];
            [t launchAndReturnError:nil];
        });
    };

    if (!_rotationFadeAnim) {
        launchRotate();
        return;
    }

    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect frame = scr ? scr.frame : NSMakeRect(0, 0, 952, 1520);
    if (!_rotFadeWin) {
        _rotFadeWin = [[NSWindow alloc] initWithContentRect:frame
                                                  styleMask:NSWindowStyleMaskBorderless
                                                    backing:NSBackingStoreBuffered
                                                      defer:NO];
        _rotFadeWin.opaque = NO;
        _rotFadeWin.backgroundColor = [NSColor colorWithWhite:0.02 alpha:0.90];
        _rotFadeWin.ignoresMouseEvents = YES;
        _rotFadeWin.hasShadow = NO;
        _rotFadeWin.level = CGShieldingWindowLevel() + 1;
        _rotFadeWin.collectionBehavior = NSWindowCollectionBehaviorCanJoinAllSpaces
                                       | NSWindowCollectionBehaviorFullScreenAuxiliary;
    } else {
        [_rotFadeWin setFrame:frame display:YES];
    }

    _rotFadeWin.alphaValue = 0.0;
    [_rotFadeWin orderFrontRegardless];
    __weak typeof(self) weakSelf = self;
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.10;
        self->_rotFadeWin.animator.alphaValue = 1.0;
    } completionHandler:^{
        launchRotate();
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(260 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            BaldurOskApp *s = weakSelf;
            if (!s || !s->_rotFadeWin) return;
            NSScreen *ns = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
            if (ns) [s->_rotFadeWin setFrame:ns.frame display:YES];
            [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx2) {
                ctx2.duration = 0.18;
                s->_rotFadeWin.animator.alphaValue = 0.0;
            } completionHandler:^{
                [s->_rotFadeWin orderOut:nil];
                s->_rotFadeWin = nil;
            }];
        });
    }];
}

- (void)requestRootPowerAction:(NSString *)cmd {
    oskLog("baldur-osk: requesting root power action=%s", cmd.UTF8String);
    [cmd writeToFile:@"/tmp/baldur-power-req" atomically:YES encoding:NSUTF8StringEncoding error:nil];
}

- (void)wakeDisplayIfAsleep {
    if (_displayAsleep || CGDisplayIsAsleep(baldurBuiltinDisplay())) {
        oskLog("baldur-osk: short power press while display asleep -> caffeinate -u -t 1");
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            NSTask *t = [[NSTask alloc] init];
            t.executableURL = [NSURL fileURLWithPath:@"/usr/bin/caffeinate"];
            t.arguments = @[ @"-u", @"-t", @"1" ];
            [t launchAndReturnError:nil];
        });
    }
}

// -----------------------------------------------------------------------------
// Trackpad & Gesture Preferences Sync (macOS global defaults + Virtual Trackpad)
// -----------------------------------------------------------------------------
- (void)syncTrackpadPrefsToSystem {
    CFPreferencesSetValue(CFSTR("com.apple.trackpad.scaling"),
                          (__bridge CFNumberRef)@(_trackingSpeed),
                          kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSetValue(CFSTR("com.apple.trackpad.scrolling"),
                          (__bridge CFNumberRef)@(_scrollSpeed),
                          kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSetValue(CFSTR("com.apple.swipescrolldirection"),
                          _naturalScroll ? kCFBooleanTrue : kCFBooleanFalse,
                          kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSynchronize(kCFPreferencesAnyApplication, kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);

    CFPreferencesSetAppValue(CFSTR("Clicking"), _tapToClick ? kCFBooleanTrue : kCFBooleanFalse,
                             CFSTR("com.apple.AppleMultitouchTrackpad"));
    CFPreferencesSetAppValue(CFSTR("TrackpadRightClick"), _twoFingerRightClick ? kCFBooleanTrue : kCFBooleanFalse,
                             CFSTR("com.apple.AppleMultitouchTrackpad"));
    CFPreferencesSetAppValue(CFSTR("Dragging"), _tapDrag ? kCFBooleanTrue : kCFBooleanFalse,
                             CFSTR("com.apple.AppleMultitouchTrackpad"));
    CFPreferencesAppSynchronize(CFSTR("com.apple.AppleMultitouchTrackpad"));

    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [ud setDouble:_trackingSpeed forKey:@"BaldurTrackpadSpeed"];
    [ud setDouble:_scrollSpeed forKey:@"BaldurTrackpadScrollSpeed"];
    [ud setBool:_naturalScroll forKey:@"BaldurNaturalScroll"];
    [ud setBool:_tapToClick forKey:@"BaldurTapToClick"];
    [ud setBool:_twoFingerRightClick forKey:@"BaldurTwoFingerRight"];
    [ud setBool:_tapDrag forKey:@"BaldurTapDrag"];

    _trackpadOverlay.trackingGain = _trackingSpeed;
    _trackpadOverlay.scrollGain = _scrollSpeed;
    _trackpadOverlay.naturalScroll = _naturalScroll;
    _trackpadOverlay.tapToClick = _tapToClick;
    _trackpadOverlay.twoFingerRightClick = _twoFingerRightClick;
    _trackpadOverlay.tapDrag = _tapDrag;
    [_trackpadOverlay syncSettings];
}

// -----------------------------------------------------------------------------
// BaldurControlCenterDelegate Implementation
// -----------------------------------------------------------------------------
- (void)ccSelectDirectTouch:(BOOL)directTouch {
    _trackpadMode = !directTouch;
    [[NSUserDefaults standardUserDefaults] setBool:_trackpadMode forKey:@"BaldurTrackpadMode"];
    if (_trackpadMode) [_trackpadOverlay show];
    else [_trackpadOverlay hide];
    [self updateStatusBarIcon];
    [self refreshControlCenter];
    [self showRotationHud:(_trackpadMode ? @"Virtual Trackpad On" : @"Direct Touch On")
                 subtitle:(_trackpadMode ? @"1-finger move · 2-finger scroll & right click" : @"Native multi-touch active")
                   symbol:(_trackpadMode ? @"rectangle.and.hand.point.up.left.filled" : @"hand.point.up.left.fill")];
}

- (void)ccToggleKeyboardManual {
    [_controlCenter hide];
    if (_visible) {
        [self userDismissKeyboard];
    } else {
        // Manual reveal ALWAYS works even when a physical external keyboard is attached!
        _autoShown = NO;
        [self showKeyboard];
    }
}

- (void)ccToggleKeyboardDockMode {
    [self toggleDockMode:nil];
    [self refreshControlCenter];
}

- (void)ccToggleAutoPopup {
    _autoPopupEnabled = !_autoPopupEnabled;
    [[NSUserDefaults standardUserDefaults] setBool:_autoPopupEnabled forKey:@"BaldurOskAutoPopup"];
    if (!_autoPopupEnabled && _autoShown) {
        _autoShown = NO;
        [self hideKeyboard];
    }
    [self refreshControlCenter];
}

- (void)ccToggleHideOskOnExternalKbd {
    _hideOskOnExternalKbd = !_hideOskOnExternalKbd;
    [[NSUserDefaults standardUserDefaults] setBool:_hideOskOnExternalKbd forKey:@"BaldurHideOskOnExtKbd"];
    [self applyExternalKeyboardPolicy:NO];
    [self refreshControlCenter];
}

- (void)ccToggleUnlockEnabled {
    if (!_unlockStore.hasConfiguredUnlock) {
        [self ccOpenUnlockSetup];
        return;
    }
    _unlockStore.enabled = !_unlockStore.enabled;
    [_unlockStore save];
    [self refreshControlCenter];
}

- (void)ccTriggerLockNow {
    [_controlCenter hide];
    [_unlockSetup close];
    if (_visible) [self hideKeyboard];
    if (_pillPanel.isVisible) {
        _pillGlass.state = NSVisualEffectStateInactive;
        [_pillPanel orderOut:nil];
    }
    if (_trackpadOverlay.visible) [_trackpadOverlay hide];
    [_lockScreen lockNow];
}

- (void)ccOpenUnlockSetup {
    [_controlCenter hide];
    [_unlockSetup show];
}

- (void)ccSetTrackingSpeed:(double)speed {
    _trackingSpeed = MAX(0.40, MIN(2.20, speed));
    [self syncTrackpadPrefsToSystem];
}

- (void)ccSetScrollSpeed:(double)speed {
    _scrollSpeed = MAX(0.30, MIN(2.00, speed));
    [self syncTrackpadPrefsToSystem];
}

- (void)ccToggleNaturalScroll {
    _naturalScroll = !_naturalScroll;
    [self syncTrackpadPrefsToSystem];
    [self refreshControlCenter];
}

- (void)ccToggleTapToClick {
    _tapToClick = !_tapToClick;
    [self syncTrackpadPrefsToSystem];
    [self refreshControlCenter];
}

- (void)ccToggleTwoFingerRightClick {
    _twoFingerRightClick = !_twoFingerRightClick;
    [self syncTrackpadPrefsToSystem];
    [self refreshControlCenter];
}

- (void)ccToggleTapDrag {
    _tapDrag = !_tapDrag;
    [self syncTrackpadPrefsToSystem];
    [self refreshControlCenter];
}

- (void)ccSetRotationLocked:(BOOL)locked {
    if (_rotLocked == locked) return;
    [self writeRotationLockedPref:locked];
    if (locked) {
        [self showRotationHud:@"Rotation Locked"
                     subtitle:@"Auto-rotation paused"
                       symbol:@"lock.rotation"];
    } else {
        [self showRotationHud:@"Auto-Rotate On"
                     subtitle:(_dynamicVolumeKeys ? @"Touch & volume aligned to screen" : @"6-axis IMU rotation resumed")
                       symbol:@"rectangle.landscape.rotate"];
    }
}

- (void)ccRotateToDeg:(int)deg {
    [_controlCenter hide];
    [self performRotationToDeg:deg];
}

- (void)ccToggleDynamicVolumeKeys {
    _dynamicVolumeKeys = !_dynamicVolumeKeys;
    [[NSUserDefaults standardUserDefaults] setBool:_dynamicVolumeKeys forKey:@"BaldurDynamicVolumeKeys"];
    [self syncDynamicVolumeKeys];
    [self refreshControlCenter];
    [self showRotationHud:(_dynamicVolumeKeys ? @"Dynamic Volume Keys On" : @"Dynamic Volume Keys Off")
                 subtitle:(_dynamicVolumeKeys ? @"Vol+ / Vol− follow screen orientation" : @"Hardware button mapping")
                   symbol:@"speaker.wave.2.fill"];
}

- (void)ccToggleRotationFadeAnim {
    _rotationFadeAnim = !_rotationFadeAnim;
    [[NSUserDefaults standardUserDefaults] setBool:_rotationFadeAnim forKey:@"BaldurRotationFadeAnim"];
    [self refreshControlCenter];
}

- (void)ccSelectRefreshRateHz:(int)hz {
    if (hz < 30 || hz > 240) return;
    _targetRefreshHz = hz;
    [[NSUserDefaults standardUserDefaults] setInteger:hz forKey:@"BaldurRefreshHzV1"];
    _applyingDisplayMode = YES;
    BOOL ok = baldurApplyRefreshRateHz(hz, _targetScalePct);
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(300 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        s->_applyingDisplayMode = NO;
        [s refreshControlCenter];
        if (ok) {
            [s showRotationHud:[NSString stringWithFormat:@"Refresh Rate: %d Hz", hz]
                      subtitle:@"Synced with display settings"
                        symbol:@"display"];
        }
    });
}

- (void)ccSelectScalePercent:(int)pct {
    if (pct < 100 || pct > 250) return;
    _targetScalePct = pct;
    [[NSUserDefaults standardUserDefaults] setInteger:pct forKey:@"BaldurScalePercentV2"];
    _applyingDisplayMode = YES;
    baldurApplyDisplayScaleAndRate(pct, (double)_targetRefreshHz);
    __weak typeof(self) weakSelf = self;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(400 * NSEC_PER_MSEC)),
                   dispatch_get_main_queue(), ^{
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        s->_applyingDisplayMode = NO;
        [s positionPanels];
        [s refreshControlCenter];
    });
}

static OSStatus baldurSendLoginWindowRestartEvent(void) {
    const char *bundleId = "com.apple.loginwindow";
    AEAddressDesc targetDesc;
    OSStatus err = AECreateDesc(typeApplicationBundleID, bundleId, (Size)strlen(bundleId), &targetDesc);
    if (err != noErr) return err;
    AppleEvent event;
    err = AECreateAppleEvent(kCoreEventClass, kAERestart, &targetDesc, kAutoGenerateReturnID, kAnyTransactionID, &event);
    AEDisposeDesc(&targetDesc);
    if (err != noErr) return err;
    err = AESendMessage(&event, NULL, kAENoReply | kAECanInteract, 1000);
    AEDisposeDesc(&event);
    return err;
}

- (void)triggerGuaranteedDirectReboot {
    OSStatus aeErr = baldurSendLoginWindowRestartEvent();
    oskLog("baldur-osk: direct reboot requested (loginwindow kAERestart rc=%d)", (int)aeErr);
    // Guarantee reboot via uid=0 firstboot root helper (/tmp/baldur-reboot-now -> /bin/sync && /sbin/reboot)
    // if loginwindow does not complete restart (1.5s grace on AE ok, 0.35s on AE error/TCC block).
    int64_t delayMs = (aeErr == noErr) ? 1500 : 350;
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delayMs * NSEC_PER_MSEC),
                   dispatch_get_main_queue(), ^{
        oskLog("baldur-osk: firing root reboot fallback (/tmp/baldur-reboot-now)");
        [@"reboot-now\n" writeToFile:@"/tmp/baldur-reboot-now" atomically:YES encoding:NSUTF8StringEncoding error:nil];
        [@"reboot-now\n" writeToFile:@"/tmp/baldur-power-req" atomically:YES encoding:NSUTF8StringEncoding error:nil];
    });
}

- (void)ccToggleBypassPower {
    int cur = 0; size_t sz = sizeof(cur);
    (void)sysctlbyname("kern.unixnu_charge_hold", &cur, &sz, NULL, 0);
    int next = cur ? 0 : 1;
    if (sysctlbyname("kern.unixnu_charge_hold", NULL, NULL, &next, sizeof(next)) == 0) {
        [self showRotationHud:(next ? @"Bypass Power On" : @"Bypass Power Off")
                     subtitle:(next ? @"Powered directly from charger" : @"Normal battery charging")
                       symbol:(next ? @"bolt.fill" : @"battery.100")];
    }
    [self refreshControlCenter];
}

- (void)ccRequestRestartToAndroid {
    [_controlCenter hide];
    // Defer modal alert to next main-queue turn so touch/mouse event handling & popover teardown finish cleanly.
    __weak typeof(self) weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        [NSApp activateIgnoringOtherApps:YES];
        NSAlert *alert = [[NSAlert alloc] init];
        alert.messageText = @"Restart to Android?";
        alert.informativeText = @"macOS will restart and boot back into Android via tries=1 (Slot A). Save your open work first.";
        [alert addButtonWithTitle:@"Restart"];
        [alert addButtonWithTitle:@"Cancel"];
        alert.alertStyle = NSAlertStyleWarning;
        [alert layout];
        alert.window.level = NSPopUpMenuWindowLevel + 4;
        if ([alert runModal] == NSAlertFirstButtonReturn) {
            [s showRotationHud:@"Restarting to Android…"
                      subtitle:@"Switching to Slot A via tries=1"
                        symbol:@"arrow.triangle.2.circlepath.circle"];
            [s triggerGuaranteedDirectReboot];
        }
    });
}

// -----------------------------------------------------------------------------
// External Keyboard Auto-Hide Policy
// -----------------------------------------------------------------------------
- (BOOL)shouldSuppressAutoOskForExternalKeyboard {
    if (getuid() == 0 || _systemScreenLocked) return NO;
    return _hideOskOnExternalKbd && _extKbdMonitor.externalKeyboardConnected;
}

- (void)handleSystemScreenLockChanged:(BOOL)locked source:(const char *)src {
    if (locked == _systemScreenLocked) return;
    _systemScreenLocked = locked;
    oskLog("baldur-osk: systemScreenLocked=%d source=%s", (int)locked, src ? src : "?");
    if (locked) {
        [_controlCenter hide];
        [_unlockSetup close];
        // Elevate OSK above native ScreenLock shield & force visible even if an external USB
        // keyboard was attached before sleep (never strand user at an un-typeable password screen!)
        _kbdPanel.level = (NSWindowLevel)(CGShieldingWindowLevel() + 1);
        _pillPanel.level = (NSWindowLevel)(CGShieldingWindowLevel() + 1);
        _autoShown = NO;
        [self showKeyboard];
    } else {
        NSWindowLevel base = baldurOskBaseWindowLevel();
        _kbdPanel.level = base;
        _pillPanel.level = base;
        [_extKbdMonitor scheduleRescan];
        [self applyExternalKeyboardPolicy:NO];
    }
}

- (void)onDistScreenIsLocked:(NSNotification *)n {
    (void)n;
    [self handleSystemScreenLockChanged:YES source:"dist_screenIsLocked"];
}

- (void)onDistScreenIsUnlocked:(NSNotification *)n {
    (void)n;
    [self handleSystemScreenLockChanged:NO source:"dist_screenIsUnlocked"];
}

- (void)applyExternalKeyboardPolicy:(BOOL)showHud {
    if (getuid() == 0) return;
    if ([self shouldSuppressAutoOskForExternalKeyboard]) {
        _autoShown = NO;
        if (_visible) {
            _visible = NO;
            _kbdGlass.state = NSVisualEffectStateInactive;
            [_kbdPanel orderOut:nil];
        }
        if (_pillPanel.isVisible) {
            _pillGlass.state = NSVisualEffectStateInactive;
            [_pillPanel orderOut:nil];
        }
        if (showHud) {
            NSString *kname = _extKbdMonitor.externalKeyboardName ?: @"External Keyboard";
            [self showRotationHud:@"Keyboard Connected"
                         subtitle:[NSString stringWithFormat:@"%@ · On-screen keyboard hidden", kname]
                           symbol:@"keyboard"];
        }
    } else {
        if (!_visible && !_lockScreen.locked) {
            _pillGlass.state = NSVisualEffectStateActive;
            [_pillPanel orderFrontRegardless];
        }
    }
    [self refreshControlCenter];
}

// -----------------------------------------------------------------------------
// Accessibility Text-Field Focus Auto-Popup (Background Serial Queue, 0.15s timeout)
// -----------------------------------------------------------------------------
- (BOOL)inspectFocusedTextInput:(NSString * __autoreleasing *)sigOut {
    if (!AXIsProcessTrusted()) return NO;
    AXUIElementRef sys = AXUIElementCreateSystemWide();
    if (!sys) return NO;
    AXUIElementSetMessagingTimeout(sys, 0.15f);
    CFTypeRef focusedRef = NULL;
    AXError err = AXUIElementCopyAttributeValue(sys, kAXFocusedUIElementAttribute, &focusedRef);
    CFRelease(sys);
    if (err != kAXErrorSuccess || !focusedRef) return NO;
    AXUIElementRef el = (AXUIElementRef)focusedRef;
    AXUIElementSetMessagingTimeout(el, 0.15f);

    pid_t pid = 0;
    AXUIElementGetPid(el, &pid);
    if (pid == getpid()) {
        CFRelease(el);
        return NO;
    }

    CFTypeRef roleRef = NULL, subroleRef = NULL, enabledRef = NULL;
    AXUIElementCopyAttributeValue(el, kAXRoleAttribute, &roleRef);
    AXUIElementCopyAttributeValue(el, kAXSubroleAttribute, &subroleRef);
    AXUIElementCopyAttributeValue(el, kAXEnabledAttribute, &enabledRef);

    NSString *role = (roleRef && CFGetTypeID(roleRef) == CFStringGetTypeID()) ? (__bridge NSString *)roleRef : @"";
    NSString *subrole = (subroleRef && CFGetTypeID(subroleRef) == CFStringGetTypeID()) ? (__bridge NSString *)subroleRef : @"";
    BOOL enabled = YES;
    if (enabledRef && CFGetTypeID(enabledRef) == CFBooleanGetTypeID()) {
        enabled = CFBooleanGetValue((CFBooleanRef)enabledRef) ? YES : NO;
    }

    BOOL isText = NO;
    if (enabled) {
        if ([role isEqualToString:@"AXTextField"] ||
            [role isEqualToString:@"AXComboBox"] ||
            [role isEqualToString:@"AXSearchField"] ||
            [subrole isEqualToString:@"AXSearchField"] ||
            [subrole isEqualToString:@"AXSecureTextField"]) {
            isText = YES;
        } else if ([role isEqualToString:@"AXTextArea"]) {
            Boolean settable = false;
            if ((AXUIElementIsAttributeSettable(el, kAXValueAttribute, &settable) == kAXErrorSuccess && settable) ||
                (AXUIElementIsAttributeSettable(el, kAXSelectedTextAttribute, &settable) == kAXErrorSuccess && settable)) {
                isText = YES;
            } else {
                CFTypeRef insRef = NULL;
                if (AXUIElementCopyAttributeValue(el, CFSTR("AXInsertionPointLineNumber"), &insRef) == kAXErrorSuccess && insRef) {
                    isText = YES;
                    CFRelease(insRef);
                } else {
                    NSRunningApplication *app = [NSRunningApplication runningApplicationWithProcessIdentifier:pid];
                    NSString *bid = app.bundleIdentifier ?: @"";
                    if ([bid isEqualToString:@"com.apple.Terminal"] || [bid hasPrefix:@"com.googlecode.iterm"]) {
                        isText = YES;
                    }
                }
            }
        } else {
            Boolean settable = false;
            if (AXUIElementIsAttributeSettable(el, kAXSelectedTextAttribute, &settable) == kAXErrorSuccess && settable) {
                isText = YES;
            } else {
                CFTypeRef edAnc = NULL;
                if (AXUIElementCopyAttributeValue(el, CFSTR("AXEditableAncestor"), &edAnc) == kAXErrorSuccess && edAnc) {
                    isText = YES;
                    CFRelease(edAnc);
                }
            }
        }
    }

    if (isText && sigOut) {
        CFTypeRef posRef = NULL;
        CGPoint pt = CGPointZero;
        if (AXUIElementCopyAttributeValue(el, kAXPositionAttribute, &posRef) == kAXErrorSuccess && posRef) {
            AXValueGetValue((AXValueRef)posRef, kAXValueTypeCGPoint, &pt);
            CFRelease(posRef);
        }
        *sigOut = [NSString stringWithFormat:@"%d:%@:%@:%.0f,%.0f", (int)pid, role, subrole, pt.x, pt.y];
    }

    if (roleRef) CFRelease(roleRef);
    if (subroleRef) CFRelease(subroleRef);
    if (enabledRef) CFRelease(enabledRef);
    CFRelease(el);
    return isText;
}

- (void)pollTextFocus {
    if (getuid() == 0 || _displayAsleep || _lockScreen.locked) {
        return;
    }

    // Fallback detection in case distnoted delayed com.apple.screenIsLocked / unlocked
    BOOL sysLocked = baldurIsSystemScreenLocked();
    if (sysLocked != _systemScreenLocked) {
        [self handleSystemScreenLockChanged:sysLocked source:"cg_session_poll"];
    }
    if (_systemScreenLocked) {
        if (!_visible) [self showKeyboard];
        return;
    }

    if (!_autoPopupEnabled || [self shouldSuppressAutoOskForExternalKeyboard]) {
        return;
    }

    // Zero-TCC detection of macOS password dialogs (SecurityAgent / sudo / Keychain), where
    // macOS blocks AXUIElement inspection while Secure Event Input is active.
    BOOL secNow = baldurIsSecureEventInputEnabled();
    BOOL secRising = (secNow && !_wasSecureInput);
    BOOL secFalling = (!secNow && _wasSecureInput);
    _wasSecureInput = secNow;
    if (secRising && !_visible) {
        _autoShown = YES;
        _userDismissedThisFocus = NO;
        oskLog("baldur-osk: auto-popup for Secure Event Input (password field)");
        [self showKeyboard];
        return;
    }
    if (secNow) return;
    if (secFalling && _autoShown && _visible && !_lastTextFocusSig) {
        _autoShown = NO;
        [self hideKeyboard];
    }

    if (!__sync_bool_compare_and_swap(&_axBusy, 0, 1)) return;
    if (!_axQueue) _axQueue = dispatch_queue_create("org.baldur.osk.ax", DISPATCH_QUEUE_SERIAL);
    __weak typeof(self) weakSelf = self;
    dispatch_async(_axQueue, ^{
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        BOOL trusted = AXIsProcessTrusted() ? YES : NO;
        NSString *sig = nil;
        BOOL isText = trusted ? [s inspectFocusedTextInput:&sig] : NO;
        dispatch_async(dispatch_get_main_queue(), ^{
            __sync_lock_test_and_set(&s->_axBusy, 0);
            if (!s->_axTrustedLogged || (trusted && s->_axTrustedLogged == 1)) {
                s->_axTrustedLogged = trusted ? 2 : 1;
                oskLog("baldur-osk: AXIsProcessTrusted=%d", (int)trusted);
            }
            if (!trusted || s->_displayAsleep || !s->_autoPopupEnabled || s->_lockScreen.locked ||
                [s shouldSuppressAutoOskForExternalKeyboard]) {
                return;
            }
            if (isText) {
                s->_nonTextTicks = 0;
                BOOL focusChanged = (sig && (![s->_lastTextFocusSig isEqualToString:sig]));
                if (focusChanged) {
                    s->_lastTextFocusSig = sig;
                    s->_userDismissedThisFocus = NO;
                }
                if (!s->_visible && !s->_userDismissedThisFocus) {
                    s->_autoShown = YES;
                    oskLog("baldur-osk: auto-popup for %s", sig ? sig.UTF8String : "text");
                    [s showKeyboard];
                }
            } else {
                if (++s->_nonTextTicks >= 2) {
                    s->_lastTextFocusSig = nil;
                    s->_userDismissedThisFocus = NO;
                    if (s->_autoShown && s->_visible) {
                        s->_autoShown = NO;
                        [s hideKeyboard];
                    }
                }
            }
        });
    });
}

// -----------------------------------------------------------------------------
// Hardware Volume OSD & Power Button Polling
// -----------------------------------------------------------------------------
- (void)showVolumeOsd:(int)delta {
    _volPct = MAX(0, MIN(100, _volPct + delta * 6));
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        NSTask *t = [[NSTask alloc] init];
        t.executableURL = [NSURL fileURLWithPath:@"/usr/bin/osascript"];
        t.arguments = @[ @"-e", [NSString stringWithFormat:@"set volume output volume %d", self->_volPct] ];
        [t launchAndReturnError:nil];
    });
    if (!_volPanel) {
        NSVisualEffectView *vg = nil;
        _volPanel = baldurMakeGlassPanel(NSMakeRect(0, 0, 248, 56), 22.0, NO, &vg);
        _volGlass = vg;
        _volPanel.level = NSPopUpMenuWindowLevel + 2;
        _volView = [[BaldurVolOsdView alloc] initWithFrame:vg.bounds];
        _volView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
        [vg addSubview:_volView];
    }
    _volView.levelPct = _volPct;
    BOOL swapped = baldur_should_swap_volume_keys(_lastRotDeg, _dynamicVolumeKeys ? true : false) ? YES : NO;
    _volView.subtitle = [NSString stringWithFormat:@"Volume %d%%  (%s%s)",
                         _volPct, delta > 0 ? "Vol+" : "Vol-", swapped ? " · Aligned" : ""];
    [_volView setNeedsDisplay:YES];

    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
    CGFloat w = 248.0, h = 56.0;
    [_volPanel setFrame:NSMakeRect(round(vf.origin.x + (vf.size.width - w) * 0.5),
                                   round(NSMaxY(vf) - h - 42.0), w, h)
                display:YES];
    _volGlass.state = NSVisualEffectStateActive;
    [_volPanel orderFrontRegardless];

    [_volHideTimer invalidate];
    __weak typeof(self) weakSelf = self;
    _volHideTimer = [NSTimer scheduledTimerWithTimeInterval:1.6 repeats:NO block:^(NSTimer *t) {
        (void)t;
        BaldurOskApp *s = weakSelf;
        if (!s || !s->_volPanel) return;
        s->_volGlass.state = NSVisualEffectStateInactive;
        [s->_volPanel orderOut:nil];
    }];
}

- (void)pollHardwareButtons {
    if (!_buttonsSvc) {
        _buttonsSvc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("BaldurButtons"));
        if (!_buttonsSvc) return;
        [self syncDynamicVolumeKeys];
    }
    CFTypeRef prop = IORegistryEntryCreateCFProperty(_buttonsSvc, CFSTR("baldur-power-short"), kCFAllocatorDefault, 0);
    if (prop) {
        uint32_t val = 0;
        if (CFGetTypeID(prop) == CFNumberGetTypeID()) {
            CFNumberGetValue((CFNumberRef)prop, kCFNumberSInt32Type, &val);
        }
        CFRelease(prop);
        if (!_pwrInitDone) {
            _lastPowerShort = val;
            _pwrInitDone = YES;
        } else if (val > _lastPowerShort) {
            _lastPowerShort = val;
            [self wakeDisplayIfAsleep];
        }
    }
    CFTypeRef liveProp = IORegistryEntryCreateCFProperty(_buttonsSvc, CFSTR("baldur-buttons-live"), kCFAllocatorDefault, 0);
    if (liveProp) {
        if (CFGetTypeID(liveProp) == CFStringGetTypeID()) {
            char buf[256];
            if (CFStringGetCString((CFStringRef)liveProp, buf, sizeof(buf), kCFStringEncodingUTF8)) {
                unsigned vu = 0, vd = 0;
                const char *pu = strstr(buf, "vol+=");
                const char *pd = strstr(buf, "vol-=");
                if (pu && pd && sscanf(pu, "vol+=%u", &vu) == 1 && sscanf(pd, "vol-=%u", &vd) == 1) {
                    if (!_volInitDone) {
                        _lastVolUp = vu;
                        _lastVolDn = vd;
                        _volInitDone = YES;
                    } else {
                        if (vu > _lastVolUp) {
                            int raw = (int)(vu - _lastVolUp);
                            _lastVolUp = vu;
                            int eff = _kernelVolSwapActive
                                ? raw
                                : baldur_apply_volume_delta(raw, _lastRotDeg, _dynamicVolumeKeys ? true : false);
                            oskLog("baldur-osk: hardware vol+ raw=+%d eff=%+d", raw, eff);
                            [self showVolumeOsd:eff];
                        }
                        if (vd > _lastVolDn) {
                            int raw = -(int)(vd - _lastVolDn);
                            _lastVolDn = vd;
                            int eff = _kernelVolSwapActive
                                ? raw
                                : baldur_apply_volume_delta(raw, _lastRotDeg, _dynamicVolumeKeys ? true : false);
                            oskLog("baldur-osk: hardware vol- raw=%d eff=%+d", raw, eff);
                            [self showVolumeOsd:eff];
                        }
                    }
                }
            }
        }
        CFRelease(liveProp);
    }
}

- (void)savePrefs {
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    [ud setDouble:_floatW forKey:@"BaldurOskFloatW"];
    [ud setDouble:_floatH forKey:@"BaldurOskFloatH"];
    [ud setBool:_docked forKey:@"BaldurOskDocked"];
}

- (void)positionPanels {
    NSScreen *scr = [NSScreen mainScreen] ?: NSScreen.screens.firstObject;
    NSRect vf = scr ? scr.visibleFrame : NSMakeRect(0, 0, 952, 1520);
    CGFloat w, h, x, y;
    if (_docked) {
        w = round(MAX(420.0, vf.size.width - 24.0));
        h = round(MAX(240.0, MIN(310.0, vf.size.height * 0.30)));
        x = round(vf.origin.x + (vf.size.width - w) * 0.5);
        y = round(vf.origin.y + 12.0);
    } else {
        w = round(MAX(340.0, MIN(vf.size.width - 24.0, _floatW)));
        h = round(MAX(205.0, MIN(380.0, _floatH)));
        x = round(NSMaxX(vf) - w - 18.0);
        y = round(vf.origin.y + 78.0);
    }
    _kbdView.dockedMode = _docked;
    [_kbdPanel setFrame:NSMakeRect(x, y, w, h) display:YES];
    [_kbdView setNeedsDisplay:YES];

    CGFloat pw = 46.0, ph = 46.0;
    [_pillPanel setFrame:NSMakeRect(NSMaxX(vf) - pw - 16.0, vf.origin.y + 22.0, pw, ph) display:YES];

    if (_lockScreen.locked) {
        _kbdGlass.state = NSVisualEffectStateInactive;
        [_kbdPanel orderOut:nil];
        _pillGlass.state = NSVisualEffectStateInactive;
        [_pillPanel orderOut:nil];
        [_lockScreen relayoutForScreenChange];
    } else if (_visible) {
        _kbdGlass.state = NSVisualEffectStateActive;
        [_kbdPanel orderFrontRegardless];
        _pillGlass.state = NSVisualEffectStateInactive;
        [_pillPanel orderOut:nil];
    } else if ([self shouldSuppressAutoOskForExternalKeyboard]) {
        _kbdGlass.state = NSVisualEffectStateInactive;
        [_kbdPanel orderOut:nil];
        _pillGlass.state = NSVisualEffectStateInactive;
        [_pillPanel orderOut:nil];
    } else {
        _kbdGlass.state = NSVisualEffectStateInactive;
        [_kbdPanel orderOut:nil];
        _pillGlass.state = NSVisualEffectStateActive;
        [_pillPanel orderFrontRegardless];
    }

    if (_trackpadOverlay.visible) [_trackpadOverlay reposition];
}

- (void)toggleDockMode:(id)sender {
    (void)sender;
    _docked = !_docked;
    [self savePrefs];
    [self positionPanels];
}

- (void)showKeyboard {
    if (_lockScreen.locked) return;
    _visible = YES;
    _pillGlass.state = NSVisualEffectStateInactive;
    [_pillPanel orderOut:nil];
    _kbdGlass.state = NSVisualEffectStateActive;
    _kbdPanel.alphaValue = 0.0;
    [_kbdPanel orderFrontRegardless];
    [NSAnimationContext runAnimationGroup:^(NSAnimationContext *ctx) {
        ctx.duration = 0.14;
        self->_kbdPanel.animator.alphaValue = 1.0;
    } completionHandler:nil];
    [self refreshControlCenter];
}

- (void)hideKeyboard {
    _visible = NO;
    _kbdGlass.state = NSVisualEffectStateInactive;
    [_kbdPanel orderOut:nil];
    if (!_lockScreen.locked && ![self shouldSuppressAutoOskForExternalKeyboard]) {
        _pillGlass.state = NSVisualEffectStateActive;
        [_pillPanel orderFrontRegardless];
    } else {
        _pillGlass.state = NSVisualEffectStateInactive;
        [_pillPanel orderOut:nil];
    }
    [self refreshControlCenter];
}

- (void)userDismissKeyboard {
    _autoShown = NO;
    if (_lastTextFocusSig) _userDismissedThisFocus = YES;
    [self hideKeyboard];
}

- (void)applicationDidFinishLaunching:(NSNotification *)notification {
    (void)notification;
    NSUserDefaults *ud = [NSUserDefaults standardUserDefaults];
    _floatW = [ud doubleForKey:@"BaldurOskFloatW"];
    _floatH = [ud doubleForKey:@"BaldurOskFloatH"];
    if (_floatW < 340.0) _floatW = 416.0;
    if (_floatH < 205.0) _floatH = 238.0;
    _docked = [ud boolForKey:@"BaldurOskDocked"];

    _autoPopupEnabled = ([ud objectForKey:@"BaldurOskAutoPopup"] == nil) ? YES : [ud boolForKey:@"BaldurOskAutoPopup"];
    _hideOskOnExternalKbd = ([ud objectForKey:@"BaldurHideOskOnExtKbd"] == nil) ? YES : [ud boolForKey:@"BaldurHideOskOnExtKbd"];
    _dynamicVolumeKeys = ([ud objectForKey:@"BaldurDynamicVolumeKeys"] == nil) ? YES : [ud boolForKey:@"BaldurDynamicVolumeKeys"];
    _rotationFadeAnim = ([ud objectForKey:@"BaldurRotationFadeAnim"] == nil) ? YES : [ud boolForKey:@"BaldurRotationFadeAnim"];
    _trackpadMode = [ud boolForKey:@"BaldurTrackpadMode"];

    _trackingSpeed = ([ud objectForKey:@"BaldurTrackpadSpeed"] == nil) ? 1.10 : [ud doubleForKey:@"BaldurTrackpadSpeed"];
    _scrollSpeed   = ([ud objectForKey:@"BaldurTrackpadScrollSpeed"] == nil) ? 1.00 : [ud doubleForKey:@"BaldurTrackpadScrollSpeed"];
    _naturalScroll = ([ud objectForKey:@"BaldurNaturalScroll"] == nil) ? YES : [ud boolForKey:@"BaldurNaturalScroll"];
    _tapToClick    = ([ud objectForKey:@"BaldurTapToClick"] == nil) ? YES : [ud boolForKey:@"BaldurTapToClick"];
    _twoFingerRightClick = ([ud objectForKey:@"BaldurTwoFingerRight"] == nil) ? YES : [ud boolForKey:@"BaldurTwoFingerRight"];
    _tapDrag       = ([ud objectForKey:@"BaldurTapDrag"] == nil) ? YES : [ud boolForKey:@"BaldurTapDrag"];

    NSInteger savedPct = [ud integerForKey:@"BaldurScalePercentV2"];
    if (savedPct < 100 || savedPct > 250) {
        savedPct = 200;
        [ud setInteger:savedPct forKey:@"BaldurScalePercentV2"];
    }
    _targetScalePct = (int)savedPct;

    NSInteger savedHz = [ud integerForKey:@"BaldurRefreshHzV1"];
    if (savedHz < 30 || savedHz > 240) {
        savedHz = (NSInteger)llround(baldurCurrentRefreshRateHz());
        if (savedHz < 30 || savedHz > 240) savedHz = 165;
    }
    _targetRefreshHz = (int)savedHz;

    __weak typeof(self) weakSelf = self;
    if (getuid() != 0) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(800 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            BaldurOskApp *s = weakSelf;
            if (!s) return;
            s->_applyingDisplayMode = YES;
            baldurApplyDisplayScaleAndRate(s->_targetScalePct, (double)s->_targetRefreshHz);
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(400 * NSEC_PER_MSEC)),
                           dispatch_get_main_queue(), ^{
                BaldurOskApp *s2 = weakSelf;
                if (!s2) return;
                s2->_applyingDisplayMode = NO;
                [s2 positionPanels];
            });
        });
    }

    _hid = [[BaldurHidKbd alloc] init];
    oskLog("baldur-osk: launching pid=%d uid=%u", (int)getpid(), (unsigned)getuid());

    NSVisualEffectView *glass = nil;
    _kbdPanel = baldurMakeGlassPanel(NSMakeRect(40, 80, _floatW, _floatH), 18.0, NO, &glass);
    _kbdGlass = glass;
    _kbdView = [[BaldurGlassKeyView alloc] initWithFrame:glass.bounds];
    _kbdView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _kbdView.hid = _hid;
    _hid.onConnectionChanged = ^(BOOL connected) {
        (void)connected;
        BaldurOskApp *s = weakSelf;
        if (s && s->_kbdView) [s->_kbdView setNeedsDisplay:YES];
    };
    _kbdView.onHideRequested = ^{ [weakSelf userDismissKeyboard]; };
    _kbdView.onToggleDockMode = ^{ [weakSelf toggleDockMode:nil]; };
    _kbdView.onUserResized = ^(NSSize sz) {
        BaldurOskApp *s = weakSelf;
        if (!s || s->_docked) return;
        s->_floatW = sz.width;
        s->_floatH = sz.height;
        [s savePrefs];
    };
    [glass addSubview:_kbdView];

    NSVisualEffectView *pillGlass = nil;
    _pillPanel = baldurMakeGlassPanel(NSMakeRect(560, 22, 46, 46), 23.0, NO, &pillGlass);
    _pillGlass = pillGlass;
    BaldurGlassPillView *pill = [[BaldurGlassPillView alloc] initWithFrame:pillGlass.bounds];
    pill.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    pill.onTap = ^{
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        s->_autoShown = NO;
        [s showKeyboard];
    };
    [pillGlass addSubview:pill];

    [_hid start];

    // Fast, minimal LoginWindow (uid=0) path: show touch QWERTY OSK above LoginWindow immediately!
    if (getuid() == 0) {
        _volPct = 50;
        _visible = YES;
        [self positionPanels];
        [self showKeyboard];
        [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidChangeScreenParametersNotification
                                                          object:nil
                                                           queue:[NSOperationQueue mainQueue]
                                                      usingBlock:^(NSNotification *n) {
            (void)n;
            [weakSelf positionPanels];
        }];
        oskLog("baldur-osk: LoginWindow uid=0 ready level=%ld", (long)_kbdPanel.level);
        return;
    }

    // Keep ByHost legacy screensaver password lock disabled in Aqua so Touch Lock Screen (or unlocked wake) owns wake UX
    CFPreferencesSetValue(CFSTR("askForPassword"), (__bridge CFNumberRef)@(0),
                          CFSTR("com.apple.screensaver"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSetValue(CFSTR("idleTime"), (__bridge CFNumberRef)@(0),
                          CFSTR("com.apple.screensaver"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);
    CFPreferencesSynchronize(CFSTR("com.apple.screensaver"), kCFPreferencesCurrentUser, kCFPreferencesCurrentHost);

    _unlockStore = [[BaldurUnlockStore alloc] init];
    _lockScreen = [[BaldurLockScreenController alloc] initWithStore:_unlockStore];
    _lockScreen.onLockStateChanged = ^(BOOL locked) {
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        if (!locked) {
            [s positionPanels];
            if (s->_trackpadMode) [s->_trackpadOverlay show];
        }
    };
    _unlockSetup = [[BaldurUnlockSetupController alloc] initWithStore:_unlockStore];
    _unlockSetup.onConfigChanged = ^{ [weakSelf refreshControlCenter]; };
    _unlockSetup.onTestLockRequested = ^{ [weakSelf ccTriggerLockNow]; };

    _trackpadOverlay = [[BaldurTrackpadOverlayController alloc] init];
    _trackpadOverlay.onClosed = ^{
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        s->_trackpadMode = NO;
        [[NSUserDefaults standardUserDefaults] setBool:NO forKey:@"BaldurTrackpadMode"];
        [s updateStatusBarIcon];
        [s refreshControlCenter];
    };

    _controlCenter = [[BaldurControlCenterController alloc] init];
    _controlCenter.delegate = self;

    _rotLocked = [self readRotationLockedPref];
    _statusItem = [[NSStatusBar systemStatusBar] statusItemWithLength:NSVariableStatusItemLength];
    if (_statusItem.button) {
        _statusItem.button.target = self;
        _statusItem.button.action = @selector(statusBarClicked:);
        [_statusItem.button sendActionOn:(NSEventMaskLeftMouseDown | NSEventMaskRightMouseDown)];
        [self updateStatusBarIcon];
    }

    _extKbdMonitor = [[BaldurExtKbdMonitor alloc] init];
    _extKbdMonitor.onStateChanged = ^(BOOL connected, NSString *name) {
        (void)connected; (void)name;
        [weakSelf applyExternalKeyboardPolicy:YES];
    };
    [_extKbdMonitor start];

    [self syncTrackpadPrefsToSystem];
    if (_trackpadMode) [_trackpadOverlay show];

    // DeliverImmediately so distnoted never delays com.apple.screenIsLocked until user interacts
    NSDistributedNotificationCenter *dnc = [NSDistributedNotificationCenter defaultCenter];
    [dnc addObserver:self
            selector:@selector(onDistScreenIsLocked:)
                name:@"com.apple.screenIsLocked"
              object:nil
  suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    [dnc addObserver:self
            selector:@selector(onDistScreenIsUnlocked:)
                name:@"com.apple.screenIsUnlocked"
              object:nil
  suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];

    _lastRotDeg = baldurCurrentDisplayRotationDeg();
    [self syncDynamicVolumeKeys];

    [[NSNotificationCenter defaultCenter] addObserverForName:NSApplicationDidChangeScreenParametersNotification
                                                      object:nil
                                                       queue:[NSOperationQueue mainQueue]
                                                  usingBlock:^(NSNotification *n) {
        (void)n;
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        int curDeg = baldurCurrentDisplayRotationDeg();
        BOOL rotChanged = (curDeg != s->_lastRotDeg);
        s->_lastRotDeg = curDeg;

        if (rotChanged) {
            [s syncDynamicVolumeKeys];
        } else if (!s->_applyingDisplayMode) {
            // User may have changed refresh rate directly in System Settings -> Displays
            int liveHz = (int)llround(baldurCurrentRefreshRateHz());
            if (liveHz >= 30 && liveHz <= 240 && liveHz != s->_targetRefreshHz) {
                s->_targetRefreshHz = liveHz;
                [[NSUserDefaults standardUserDefaults] setInteger:liveHz forKey:@"BaldurRefreshHzV1"];
                oskLog("baldur-osk: synced user System Settings refresh rate -> %d Hz", liveHz);
            }
        }

        if (!s->_applyingDisplayMode && rotChanged) {
            s->_applyingDisplayMode = YES;
            baldurApplyDisplayScaleAndRate(s->_targetScalePct, (double)s->_targetRefreshHz);
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(80 * NSEC_PER_MSEC)),
                           dispatch_get_main_queue(), ^{
                s->_applyingDisplayMode = NO;
                [s positionPanels];
                [s refreshControlCenter];
                NSString *name = (curDeg == 0) ? @"Portrait (0°)"
                               : (curDeg == 90) ? @"Landscape (90°)"
                               : (curDeg == 180) ? @"Portrait Inverted (180°)"
                               : @"Landscape (270°)";
                NSString *sub = s->_rotLocked
                    ? (s->_dynamicVolumeKeys ? @"Locked · Touch & volume aligned" : @"Locked · Touch aligned")
                    : (s->_dynamicVolumeKeys ? @"Auto-rotate · Touch & volume aligned" : @"Auto-rotate · Touch aligned");
                NSString *sym = (curDeg == 90 || curDeg == 270)
                    ? @"rectangle.landscape.rotate"
                    : @"rectangle.portrait.rotate";
                [s showRotationHud:[NSString stringWithFormat:@"Rotated to %@", name] subtitle:sub symbol:sym];
            });
        } else {
            [s positionPanels];
            [s refreshControlCenter];
        }
    }];

    _volPct = 50;
    _visible = NO;
    [self positionPanels];
    [self hideKeyboard];
    [self applyExternalKeyboardPolicy:NO];

    NSNotificationCenter *wnc = [[NSWorkspace sharedWorkspace] notificationCenter];
    void (^onSleepEvent)(NSNotification *) = ^(NSNotification *n) {
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        s->_displayAsleep = YES;
        oskLog("baldur-osk: sleep event=%s", n.name.UTF8String);
        // Pre-lock BEFORE sleep when Touch Lock Screen is enabled -> zero desktop flash on wake!
        if (s->_unlockStore.enabled && s->_unlockStore.lockOnWake &&
            s->_unlockStore.hasConfiguredUnlock && !s->_lockScreen.locked) {
            [s ccTriggerLockNow];
        }
    };
    void (^onWakeEvent)(NSNotification *) = ^(NSNotification *n) {
        BaldurOskApp *s = weakSelf;
        if (!s) return;
        s->_displayAsleep = NO;
        s->_lastWakeTime = [NSDate timeIntervalSinceReferenceDate];
        oskLog("baldur-osk: wake event=%s", n.name.UTF8String);
        if (s->_unlockStore.enabled && s->_unlockStore.lockOnWake &&
            s->_unlockStore.hasConfiguredUnlock && !s->_lockScreen.locked) {
            [s ccTriggerLockNow];
        }
        // Re-verify external USB keyboard presence after S2idle wake
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1000 * NSEC_PER_MSEC)),
                       dispatch_get_main_queue(), ^{
            BaldurOskApp *s2 = weakSelf;
            if (!s2) return;
            [s2->_extKbdMonitor scheduleRescan];
            if (baldurIsSystemScreenLocked()) {
                [s2 handleSystemScreenLockChanged:YES source:"post_wake_locked"];
            }
        });
    };
    [wnc addObserverForName:NSWorkspaceWillSleepNotification object:nil queue:[NSOperationQueue mainQueue] usingBlock:onSleepEvent];
    [wnc addObserverForName:NSWorkspaceScreensDidSleepNotification object:nil queue:[NSOperationQueue mainQueue] usingBlock:onSleepEvent];
    [wnc addObserverForName:NSWorkspaceDidWakeNotification object:nil queue:[NSOperationQueue mainQueue] usingBlock:onWakeEvent];
    [wnc addObserverForName:NSWorkspaceScreensDidWakeNotification object:nil queue:[NSOperationQueue mainQueue] usingBlock:onWakeEvent];

    [NSTimer scheduledTimerWithTimeInterval:0.15 repeats:YES block:^(NSTimer *t) {
        (void)t;
        [weakSelf pollHardwareButtons];
    }];
    [NSTimer scheduledTimerWithTimeInterval:0.40 repeats:YES block:^(NSTimer *t) {
        (void)t;
        [weakSelf pollTextFocus];
    }];
}
@end

// -----------------------------------------------------------------------------
// Root CLI Helper for NativeUfs CRC32-Verified Force-Slot-A (zero AppKit init)
// Usage (run as uid=0):
//   baldur-osk --force-slot-a    : invoke NativeUfs baldur-force-slot-a = 1, log status, sync()
//   baldur-osk --probe-slot-a    : invoke NativeUfs baldur-force-slot-a = 2 (read-only dry-run)
//   baldur-osk --reboot-android  : force-slot-a + sync() + /sbin/reboot
// -----------------------------------------------------------------------------
static int baldurRunNativeUfsSlotA(int32_t op, const char *modeName) {
    io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("NativeUfs"));
    if (svc == IO_OBJECT_NULL) {
        fprintf(stderr, "baldur-osk %s: NativeUfs IOService not found\n", modeName);
        oskLog("baldur-osk %s: NativeUfs IOService not found", modeName);
        return 2;
    }

    CFNumberRef num = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt32Type, &op);
    IOReturn rc = kIOReturnNoMemory;
    if (num) {
        rc = IORegistryEntrySetCFProperty(svc, CFSTR("baldur-force-slot-a"), num);
        CFRelease(num);
    }

    char statusBuf[512];
    snprintf(statusBuf, sizeof(statusBuf), "<unavailable>");
    CFTypeRef st = IORegistryEntryCreateCFProperty(svc, CFSTR("baldur-slot-a-status"), kCFAllocatorDefault, 0);
    if (st) {
        if (CFGetTypeID(st) == CFStringGetTypeID()) {
            CFStringGetCString((CFStringRef)st, statusBuf, sizeof(statusBuf), kCFStringEncodingUTF8);
        }
        CFRelease(st);
    }
    IOObjectRelease(svc);

    printf("baldur-osk %s: rc=0x%x status=%s\n", modeName, (unsigned)rc, statusBuf);
    fflush(stdout);
    oskLog("baldur-osk %s: rc=0x%x status=%s", modeName, (unsigned)rc, statusBuf);

    if (op == 1) sync();
    return (rc == kIOReturnSuccess) ? 0 : 1;
}

int main(int argc, const char *argv[]) {
    if (argc >= 2 && argv[1]) {
        if (strcmp(argv[1], "--force-slot-a") == 0) {
            return baldurRunNativeUfsSlotA(1, "--force-slot-a");
        }
        if (strcmp(argv[1], "--probe-slot-a") == 0) {
            return baldurRunNativeUfsSlotA(2, "--probe-slot-a");
        }
        if (strcmp(argv[1], "--reboot-android") == 0) {
            int rc = baldurRunNativeUfsSlotA(1, "--reboot-android");
            sync();
            execl("/sbin/reboot", "reboot", (char *)NULL);
            return rc ? rc : 1;
        }
    }
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
        BaldurOskApp *delegate = [[BaldurOskApp alloc] init];
        app.delegate = delegate;
        [app run];
    }
    return 0;
}
