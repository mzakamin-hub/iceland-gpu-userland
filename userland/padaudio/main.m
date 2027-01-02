// SPDX-License-Identifier: BSD-2-Clause-Patent
// PadAudio — OnePlus Pad 3 Pro (OPD2513 / 6-Speaker TFA9866) Real-Time macOS Audio Tuner & EQ
#import <Cocoa/Cocoa.h>
#import <CoreAudio/CoreAudio.h>
#include <sys/stat.h>
#include <math.h>
#include "PadAudioConfig.h"

#define PAD_AUDIO_PROP_STATUS ((uint32_t)'PAST')

typedef struct {
    const char *name;
    float preampDb;
    float bands[PAD_AUDIO_BANDS];
    float hpfHz;
    float width;
} AudioPreset;

static const AudioPreset kPresets[6] = {
    { "Rich Bass",   -0.5f, { 3.5f,  2.5f,  0.5f,  0.5f, -0.5f,  1.0f,  1.5f }, 35.0f, 1.15f },
    { "Bass Boost", -1.5f, { 6.5f,  5.0f,  2.0f, -0.5f,  0.0f,  1.5f,  1.5f }, 30.0f, 1.20f },
    { "Balanced",    0.0f, { 2.0f,  1.5f,  0.0f,  0.0f,  0.0f,  0.5f,  1.0f }, 35.0f, 1.05f },
    { "Clear Vocal",    0.0f, { 0.0f, -1.0f, -1.5f,  3.5f,  3.0f,  1.5f,  0.5f }, 50.0f, 1.00f },
    { "Cinema",   -1.0f, { 5.0f,  3.5f,  1.5f,  1.0f,  0.5f,  2.0f,  3.0f }, 35.0f, 1.38f },
    { "Bypass",    0.0f, { 0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f,  0.0f }, 35.0f, 1.00f },
};

static const char *kBandFreqLabels[PAD_AUDIO_BANDS] = {
    "60Hz", "120Hz", "250Hz", "1kHz", "3kHz", "6kHz", "12kHz"
};
static const char *kBandRoleLabels[PAD_AUDIO_BANDS] = {
    "Sub", "Punch", "Warm", "Vocal", "Pres", "Detail", "Air"
};

static AudioDeviceID findShengDevice(void) {
    AudioObjectPropertyAddress addr = {
        kAudioHardwarePropertyDevices,
        kAudioObjectPropertyScopeGlobal,
        kAudioObjectPropertyElementMain
    };
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &addr, 0, NULL, &size) != noErr || size == 0) {
        return kAudioObjectUnknown;
    }
    UInt32 count = size / (UInt32)sizeof(AudioDeviceID);
    AudioDeviceID *devs = (AudioDeviceID *)calloc(count, sizeof(AudioDeviceID));
    if (!devs) return kAudioObjectUnknown;
    AudioDeviceID found = kAudioObjectUnknown;
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &addr, 0, NULL, &size, devs) == noErr) {
        for (UInt32 i = 0; i < count; ++i) {
            CFStringRef uid = NULL;
            UInt32 usz = sizeof(uid);
            AudioObjectPropertyAddress uaddr = {
                kAudioDevicePropertyDeviceUID,
                kAudioObjectPropertyScopeGlobal,
                kAudioObjectPropertyElementMain
            };
            if (AudioObjectGetPropertyData(devs[i], &uaddr, 0, NULL, &usz, &uid) == noErr && uid) {
                if (CFStringCompare(uid, CFSTR("ShengAudioDevice"), 0) == kCFCompareEqualTo) {
                    found = devs[i];
                }
                CFRelease(uid);
                if (found != kAudioObjectUnknown) break;
            }
        }
    }
    free(devs);
    return found;
}

@interface PadAudioController : NSObject <NSApplicationDelegate, NSWindowDelegate> {
    NSWindow *_window;
    PadAudioConfig _cfg;
    AudioDeviceID _devId;

    NSTextField *_statusBadge;
    NSLevelIndicator *_peakMeter;
    NSSwitch *_masterSwitch;
    NSSegmentedControl *_presetControl;

    NSSlider *_bandSliders[PAD_AUDIO_BANDS];
    NSTextField *_bandValLabels[PAD_AUDIO_BANDS];

    NSSlider *_preampSlider;
    NSTextField *_preampLabel;
    NSSlider *_widthSlider;
    NSTextField *_widthLabel;
    NSSegmentedControl *_hpfControl;
    NSButton *_limiterCheck;
    NSButton *_standbyCheck;
    NSTextField *_footerHint;
    NSTimer *_pollTimer;
}
@end

@implementation PadAudioController

- (void)loadInitialConfig {
    padAudioDefaultConfig(&_cfg);
    _devId = findShengDevice();

    // 1. Try reading saved file first
    FILE *fp = fopen(PAD_AUDIO_CFG_PATH, "r");
    if (fp) {
        char buf[256] = {0};
        if (fread(buf, 1, sizeof(buf) - 1, fp) > 0) {
            (void)padAudioParseConfig(buf, &_cfg);
        }
        fclose(fp);
        return;
    }

    // 2. Fallback: query live HAL plugin
    if (_devId != kAudioObjectUnknown) {
        AudioObjectPropertyAddress addr = {
            PAD_AUDIO_PROP_EQ, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        CFStringRef cf = NULL;
        UInt32 sz = sizeof(cf);
        if (AudioObjectGetPropertyData(_devId, &addr, 0, NULL, &sz, &cf) == noErr && cf) {
            char buf[256] = {0};
            if (CFStringGetCString(cf, buf, sizeof(buf), kCFStringEncodingUTF8)) {
                (void)padAudioParseConfig(buf, &_cfg);
            }
            CFRelease(cf);
        }
    }
}

- (void)pushConfigLive {
    padAudioSanitize(&_cfg);
    char buf[256] = {0};
    padAudioFormatConfig(&_cfg, buf, sizeof(buf));

    // Persist for reboot & watcher fallback
    FILE *fp = fopen(PAD_AUDIO_CFG_PATH, "w");
    if (fp) {
        fputs(buf, fp);
        fputc('\n', fp);
        fclose(fp);
        chmod(PAD_AUDIO_CFG_PATH, 0666);
    }

    // Push instantaneously over CoreAudio custom property
    if (_devId == kAudioObjectUnknown) _devId = findShengDevice();
    if (_devId != kAudioObjectUnknown) {
        AudioObjectPropertyAddress addr = {
            PAD_AUDIO_PROP_EQ, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
        };
        CFStringRef cf = CFStringCreateWithCString(kCFAllocatorDefault, buf, kCFStringEncodingUTF8);
        if (cf) {
            (void)AudioObjectSetPropertyData(_devId, &addr, 0, NULL, sizeof(cf), &cf);
            CFRelease(cf);
        }
    }
}

- (void)syncUIFromConfig {
    _masterSwitch.state = _cfg.enabled ? NSControlStateValueOn : NSControlStateValueOff;
    if (_cfg.presetIndex >= 0 && _cfg.presetIndex < 6) {
        _presetControl.selectedSegment = _cfg.presetIndex;
    } else {
        _presetControl.selectedSegment = -1;
    }
    for (int i = 0; i < PAD_AUDIO_BANDS; ++i) {
        _bandSliders[i].doubleValue = _cfg.bandDb[i];
        _bandSliders[i].enabled = _cfg.enabled;
        _bandValLabels[i].stringValue = [NSString stringWithFormat:@"%+.1f", _cfg.bandDb[i]];
    }
    _preampSlider.doubleValue = _cfg.preampDb;
    _preampSlider.enabled = _cfg.enabled;
    _preampLabel.stringValue = [NSString stringWithFormat:@"%+.1f dB", _cfg.preampDb];

    _widthSlider.doubleValue = _cfg.stereoWidth * 100.0;
    _widthSlider.enabled = _cfg.enabled;
    _widthLabel.stringValue = [NSString stringWithFormat:@"%.0f%%", _cfg.stereoWidth * 100.0];

    int hpfIdx = 1;
    if (_cfg.hpfHz < 20.0f) hpfIdx = 0;
    else if (_cfg.hpfHz <= 42.0f) hpfIdx = 1;
    else if (_cfg.hpfHz <= 60.0f) hpfIdx = 2;
    else if (_cfg.hpfHz <= 85.0f) hpfIdx = 3;
    else hpfIdx = 4;
    _hpfControl.selectedSegment = hpfIdx;
    _hpfControl.enabled = _cfg.enabled;

    _limiterCheck.state = _cfg.limiterOn ? NSControlStateValueOn : NSControlStateValueOff;
    _limiterCheck.enabled = _cfg.enabled;
    _standbyCheck.state = _cfg.standbyOn ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)onMasterToggle:(id)sender {
    (void)sender;
    _cfg.enabled = (_masterSwitch.state == NSControlStateValueOn) ? 1 : 0;
    [self syncUIFromConfig];
    [self pushConfigLive];
}

- (void)onPresetChanged:(id)sender {
    (void)sender;
    NSInteger idx = _presetControl.selectedSegment;
    if (idx < 0 || idx >= 6) return;
    const AudioPreset *p = &kPresets[idx];
    _cfg.enabled = 1;
    _cfg.preampDb = p->preampDb;
    for (int i = 0; i < PAD_AUDIO_BANDS; ++i) _cfg.bandDb[i] = p->bands[i];
    _cfg.hpfHz = p->hpfHz;
    _cfg.stereoWidth = p->width;
    _cfg.presetIndex = (int)idx;
    [self syncUIFromConfig];
    [self pushConfigLive];
}

- (void)onBandSlider:(NSSlider *)slider {
    NSInteger idx = slider.tag;
    if (idx < 0 || idx >= PAD_AUDIO_BANDS) return;
    float v = roundf((float)slider.doubleValue * 2.0f) * 0.5f;
    _cfg.bandDb[idx] = v;
    _cfg.presetIndex = -1;
    _presetControl.selectedSegment = -1;
    _bandValLabels[idx].stringValue = [NSString stringWithFormat:@"%+.1f", v];
    [self pushConfigLive];
}

- (void)onPreampChanged:(id)sender {
    (void)sender;
    float v = roundf((float)_preampSlider.doubleValue * 2.0f) * 0.5f;
    _cfg.preampDb = v;
    _cfg.presetIndex = -1;
    _presetControl.selectedSegment = -1;
    _preampLabel.stringValue = [NSString stringWithFormat:@"%+.1f dB", v];
    [self pushConfigLive];
}

- (void)onWidthChanged:(id)sender {
    (void)sender;
    float pct = roundf((float)_widthSlider.doubleValue / 5.0f) * 5.0f;
    _cfg.stereoWidth = pct / 100.0f;
    _cfg.presetIndex = -1;
    _presetControl.selectedSegment = -1;
    _widthLabel.stringValue = [NSString stringWithFormat:@"%.0f%%", pct];
    [self pushConfigLive];
}

- (void)onHpfChanged:(id)sender {
    (void)sender;
    static const float kHpfVals[5] = { 0.0f, 35.0f, 50.0f, 70.0f, 100.0f };
    NSInteger idx = _hpfControl.selectedSegment;
    if (idx >= 0 && idx < 5) _cfg.hpfHz = kHpfVals[idx];
    [self pushConfigLive];
}

- (void)onFlagsChanged:(id)sender {
    (void)sender;
    _cfg.limiterOn = (_limiterCheck.state == NSControlStateValueOn) ? 1 : 0;
    _cfg.standbyOn = (_standbyCheck.state == NSControlStateValueOn) ? 1 : 0;
    [self pushConfigLive];
}

- (void)onResetDefault:(id)sender {
    (void)sender;
    padAudioDefaultConfig(&_cfg);
    [self syncUIFromConfig];
    [self pushConfigLive];
}

- (void)onTestSound:(id)sender {
    (void)sender;
    NSTask *task = [[NSTask alloc] init];
    task.launchPath = @"/usr/bin/afplay";
    task.arguments = @[@"/System/Library/Sounds/Glass.aiff"];
    @try { [task launch]; } @catch (NSException *e) { (void)e; }
}

- (void)pollStatus {
    if (_devId == kAudioObjectUnknown) _devId = findShengDevice();
    if (_devId == kAudioObjectUnknown) {
        _statusBadge.stringValue = @"⚠ Built-in speaker driver not found";
        _peakMeter.doubleValue = 0.0;
        return;
    }
    AudioObjectPropertyAddress addr = {
        PAD_AUDIO_PROP_STATUS, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain
    };
    CFStringRef cf = NULL;
    UInt32 sz = sizeof(cf);
    if (AudioObjectGetPropertyData(_devId, &addr, 0, NULL, &sz, &cf) == noErr && cf) {
        char buf[128] = {0};
        if (CFStringGetCString(cf, buf, sizeof(buf), kCFStringEncodingUTF8)) {
            int io = 0, amp = 0;
            unsigned pk = 0;
            if (sscanf(buf, "io=%d,amp=%d,peak=%u", &io, &amp, &pk) == 3) {
                if (amp) {
                    _statusBadge.stringValue = @"● Speakers Active";
                } else if (io) {
                    _statusBadge.stringValue = @"◐ Silent Standby (amp off)";
                } else {
                    _statusBadge.stringValue = @"○ Idle Standby (amp off)";
                }
                double lvl = pk > 0 ? fmin(100.0, log10(1.0 + (double)pk / 15.0) * 55.0) : 0.0;
                _peakMeter.doubleValue = lvl;
            }
        }
        CFRelease(cf);
    }
}

- (NSTextField *)makeLabel:(NSString *)text size:(CGFloat)sz weight:(NSFontWeight)w color:(NSColor *)col {
    NSTextField *lbl = [NSTextField labelWithString:text];
    lbl.font = [NSFont systemFontOfSize:sz weight:w];
    lbl.textColor = col ?: [NSColor labelColor];
    return lbl;
}

- (void)buildUI {
    NSRect frame = NSMakeRect(0, 0, 700, 560);
    _window = [[NSWindow alloc] initWithContentRect:frame
                                          styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable)
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
    _window.title = @"PadAudio · OnePlus Pad 4 Speaker DSP";
    _window.titlebarAppearsTransparent = YES;
    _window.delegate = self;
    [_window center];

    NSVisualEffectView *bg = [[NSVisualEffectView alloc] initWithFrame:frame];
    bg.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    bg.material = NSVisualEffectMaterialUnderWindowBackground;
    bg.state = NSVisualEffectStateActive;
    _window.contentView = bg;

    // Header
    NSTextField *title = [self makeLabel:@"Speaker EQ & DSP" size:20 weight:NSFontWeightBold color:[NSColor labelColor]];
    title.frame = NSMakeRect(24, 512, 260, 28);
    [bg addSubview:title];

    _statusBadge = [self makeLabel:@"Checking driver…" size:12 weight:NSFontWeightMedium color:[NSColor secondaryLabelColor]];
    _statusBadge.frame = NSMakeRect(24, 488, 340, 18);
    [bg addSubview:_statusBadge];

    _peakMeter = [[NSLevelIndicator alloc] initWithFrame:NSMakeRect(370, 490, 190, 14)];
    _peakMeter.levelIndicatorStyle = NSLevelIndicatorStyleContinuousCapacity;
    _peakMeter.minValue = 0;
    _peakMeter.maxValue = 100;
    _peakMeter.warningValue = 75;
    _peakMeter.criticalValue = 92;
    [bg addSubview:_peakMeter];

    NSTextField *swLbl = [self makeLabel:@"DSP Power" size:12 weight:NSFontWeightMedium color:[NSColor secondaryLabelColor]];
    swLbl.frame = NSMakeRect(574, 516, 70, 18);
    [bg addSubview:swLbl];

    _masterSwitch = [[NSSwitch alloc] initWithFrame:NSMakeRect(638, 512, 42, 24)];
    _masterSwitch.target = self;
    _masterSwitch.action = @selector(onMasterToggle:);
    [bg addSubview:_masterSwitch];

    // Presets
    NSMutableArray<NSString *> *presetTitles = [NSMutableArray arrayWithCapacity:6];
    for (int i = 0; i < 6; ++i) [presetTitles addObject:[NSString stringWithUTF8String:kPresets[i].name]];
    _presetControl = [NSSegmentedControl segmentedControlWithLabels:presetTitles
                                                       trackingMode:NSSegmentSwitchTrackingSelectOne
                                                             target:self
                                                             action:@selector(onPresetChanged:)];
    _presetControl.frame = NSMakeRect(24, 444, 652, 30);
    _presetControl.segmentStyle = NSSegmentStyleRounded;
    [bg addSubview:_presetControl];

    // EQ Box
    NSBox *eqBox = [[NSBox alloc] initWithFrame:NSMakeRect(24, 210, 652, 222)];
    eqBox.title = @"7-Band Parametric EQ (Live · -12 to +12 dB)";
    eqBox.titleFont = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    [bg addSubview:eqBox];

    NSView *eqContent = eqBox.contentView;
    CGFloat colW = 630.0 / PAD_AUDIO_BANDS;
    for (int i = 0; i < PAD_AUDIO_BANDS; ++i) {
        CGFloat cx = 10.0 + i * colW;
        NSTextField *val = [self makeLabel:@"+0.0" size:11 weight:NSFontWeightSemibold color:[NSColor systemBlueColor]];
        val.alignment = NSTextAlignmentCenter;
        val.frame = NSMakeRect(cx, 172, colW, 18);
        [eqContent addSubview:val];
        _bandValLabels[i] = val;

        NSSlider *sl = [[NSSlider alloc] initWithFrame:NSMakeRect(cx + colW * 0.5 - 12, 46, 24, 122)];
        sl.minValue = -12.0;
        sl.maxValue = 12.0;
        sl.doubleValue = 0.0;
        sl.vertical = YES;
        sl.numberOfTickMarks = 5;
        sl.tickMarkPosition = NSTickMarkPositionTrailing;
        sl.continuous = YES;
        sl.tag = i;
        sl.target = self;
        sl.action = @selector(onBandSlider:);
        [eqContent addSubview:sl];
        _bandSliders[i] = sl;

        NSTextField *freq = [self makeLabel:[NSString stringWithUTF8String:kBandFreqLabels[i]] size:11 weight:NSFontWeightBold color:[NSColor labelColor]];
        freq.alignment = NSTextAlignmentCenter;
        freq.frame = NSMakeRect(cx, 24, colW, 16);
        [eqContent addSubview:freq];

        NSTextField *role = [self makeLabel:[NSString stringWithUTF8String:kBandRoleLabels[i]] size:10 weight:NSFontWeightRegular color:[NSColor secondaryLabelColor]];
        role.alignment = NSTextAlignmentCenter;
        role.frame = NSMakeRect(cx, 6, colW, 15);
        [eqContent addSubview:role];
    }

    // Advanced Controls Box
    NSBox *advBox = [[NSBox alloc] initWithFrame:NSMakeRect(24, 58, 652, 142)];
    advBox.title = @"Soundstage, Protection & Standby";
    advBox.titleFont = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    [bg addSubview:advBox];
    NSView *adv = advBox.contentView;

    // Row 1: Preamp + Stereo Width
    NSTextField *pTitle = [self makeLabel:@"Preamp Gain" size:12 weight:NSFontWeightMedium color:[NSColor labelColor]];
    pTitle.frame = NSMakeRect(12, 86, 62, 20);
    [adv addSubview:pTitle];

    _preampSlider = [[NSSlider alloc] initWithFrame:NSMakeRect(76, 86, 160, 20)];
    _preampSlider.minValue = -12.0;
    _preampSlider.maxValue = 9.0;
    _preampSlider.continuous = YES;
    _preampSlider.target = self;
    _preampSlider.action = @selector(onPreampChanged:);
    [adv addSubview:_preampSlider];

    _preampLabel = [self makeLabel:@"0.0 dB" size:12 weight:NSFontWeightSemibold color:[NSColor secondaryLabelColor]];
    _preampLabel.frame = NSMakeRect(242, 86, 64, 20);
    [adv addSubview:_preampLabel];

    NSTextField *wTitle = [self makeLabel:@"Stereo Width" size:12 weight:NSFontWeightMedium color:[NSColor labelColor]];
    wTitle.frame = NSMakeRect(326, 86, 62, 20);
    [adv addSubview:wTitle];

    _widthSlider = [[NSSlider alloc] initWithFrame:NSMakeRect(390, 86, 170, 20)];
    _widthSlider.minValue = 50.0;
    _widthSlider.maxValue = 180.0;
    _widthSlider.continuous = YES;
    _widthSlider.target = self;
    _widthSlider.action = @selector(onWidthChanged:);
    [adv addSubview:_widthSlider];

    _widthLabel = [self makeLabel:@"115%" size:12 weight:NSFontWeightSemibold color:[NSColor secondaryLabelColor]];
    _widthLabel.frame = NSMakeRect(566, 86, 56, 20);
    [adv addSubview:_widthLabel];

    // Row 2: HPF cutoff
    NSTextField *hTitle = [self makeLabel:@"High-Pass Filter" size:12 weight:NSFontWeightMedium color:[NSColor labelColor]];
    hTitle.frame = NSMakeRect(12, 48, 102, 22);
    [adv addSubview:hTitle];

    _hpfControl = [NSSegmentedControl segmentedControlWithLabels:@[@"Off", @"35Hz", @"50Hz", @"70Hz", @"100Hz"]
                                                    trackingMode:NSSegmentSwitchTrackingSelectOne
                                                          target:self
                                                          action:@selector(onHpfChanged:)];
    _hpfControl.frame = NSMakeRect(118, 46, 280, 24);
    [adv addSubview:_hpfControl];

    _limiterCheck = [NSButton checkboxWithTitle:@"Soft Limiter (anti-clipping)" target:self action:@selector(onFlagsChanged:)];
    _limiterCheck.frame = NSMakeRect(422, 48, 180, 22);
    [adv addSubview:_limiterCheck];

    // Row 3: Anti-buzz auto standby
    _standbyCheck = [NSButton checkboxWithTitle:@"Auto-power off speaker amps after 1.5 s silence"
                                         target:self
                                         action:@selector(onFlagsChanged:)];
    _standbyCheck.frame = NSMakeRect(12, 12, 580, 22);
    [adv addSubview:_standbyCheck];

    // Bottom buttons
    NSButton *testBtn = [NSButton buttonWithTitle:@"Test Chime" target:self action:@selector(onTestSound:)];
    testBtn.bezelStyle = NSBezelStyleRounded;
    testBtn.frame = NSMakeRect(24, 16, 105, 30);
    [bg addSubview:testBtn];

    NSButton *resetBtn = [NSButton buttonWithTitle:@"Reset" target:self action:@selector(onResetDefault:)];
    resetBtn.bezelStyle = NSBezelStyleRounded;
    resetBtn.frame = NSMakeRect(138, 16, 95, 30);
    [bg addSubview:resetBtn];

    _footerHint = [self makeLabel:@"Saved automatically to /Users/Shared/PadAudioEQ.cfg"
                             size:11
                           weight:NSFontWeightRegular
                            color:[NSColor tertiaryLabelColor]];
    _footerHint.alignment = NSTextAlignmentRight;
    _footerHint.frame = NSMakeRect(245, 22, 431, 18);
    [bg addSubview:_footerHint];
}

- (void)applicationDidFinishLaunching:(NSNotification *)note {
    (void)note;
    [self loadInitialConfig];
    [self buildUI];
    [self syncUIFromConfig];
    [self pushConfigLive];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];

    _pollTimer = [NSTimer scheduledTimerWithTimeInterval:0.18
                                                  target:self
                                                selector:@selector(pollStatus)
                                                userInfo:nil
                                                 repeats:YES];
    [self pollStatus];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender {
    (void)sender;
    return YES;
}

@end

int main(int argc, const char *argv[]) {
    (void)argc; (void)argv;
    @autoreleasepool {
        NSApplication *app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
        PadAudioController *ctrl = [[PadAudioController alloc] init];
        app.delegate = ctrl;
        [app run];
    }
    return 0;
}
