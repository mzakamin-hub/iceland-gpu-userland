// SPDX-License-Identifier: BSD-2-Clause-Patent
import AppKit
import AudioToolbox
import CoreAudio
import Foundation

private let kBandLabels = ["60 Hz", "120 Hz", "250 Hz", "1 kHz", "3 kHz", "6 kHz", "12 kHz"]
private let kSpeakerUID = "Speaker"

private func getStringProp(_ objID: AudioObjectID, _ sel: AudioObjectPropertySelector) -> String? {
    var a = AudioObjectPropertyAddress(mSelector: sel, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    guard AudioObjectHasProperty(objID, &a) else { return nil }
    var v: Unmanaged<CFString>?; var sz = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
    guard AudioObjectGetPropertyData(objID, &a, 0, nil, &sz, &v) == noErr, let cf = v?.takeRetainedValue() else { return nil }
    return cf as String
}
private func defaultOutDev() -> AudioDeviceID {
    var a = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyDefaultOutputDevice, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var d = AudioDeviceID(kAudioObjectUnknown); var sz = UInt32(MemoryLayout<AudioDeviceID>.size)
    _ = AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &a, 0, nil, &sz, &d); return d
}
private func isPlayingOn(_ dev: AudioDeviceID) -> Bool {
    var a = AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyDeviceIsRunningSomewhere, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var r: UInt32 = 0; var sz = UInt32(MemoryLayout<UInt32>.size)
    return AudioObjectGetPropertyData(dev, &a, 0, nil, &sz, &r) == noErr && r != 0
}
private func selfProcObj() -> AudioObjectID {
    var a = AudioObjectPropertyAddress(mSelector: kAudioHardwarePropertyTranslatePIDToProcessObject, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
    var pid = pid_t(getpid()), o: AudioObjectID = kAudioObjectUnknown; var sz = UInt32(MemoryLayout<AudioObjectID>.size)
    _ = AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject), &a, UInt32(MemoryLayout<pid_t>.size), &pid, &sz, &o); return o
}
private let paTapIn: AudioDeviceIOProc = { _, _, inData, _, _, _, _ in
    let abl = UnsafeMutableAudioBufferListPointer(UnsafeMutablePointer(mutating: inData))
    if abl.count == 1 && abl[0].mNumberChannels == 2, let p = abl[0].mData?.assumingMemoryBound(to: Float.self) {
        padaudio_ring_push_interleaved(p, abl[0].mDataByteSize / UInt32(2 * MemoryLayout<Float>.size))
    } else if abl.count >= 2, let l = abl[0].mData?.assumingMemoryBound(to: Float.self), let r = abl[1].mData?.assumingMemoryBound(to: Float.self) {
        padaudio_ring_push_planar(l, r, min(abl[0].mDataByteSize, abl[1].mDataByteSize) / UInt32(MemoryLayout<Float>.size))
    } else if abl.count == 1 && abl[0].mNumberChannels == 1, let m = abl[0].mData?.assumingMemoryBound(to: Float.self) {
        padaudio_ring_push_planar(m, m, abl[0].mDataByteSize / UInt32(MemoryLayout<Float>.size))
    }
    return noErr
}
private let paSpkOut: AudioDeviceIOProc = { _, _, _, _, outData, _, _ in
    let abl = UnsafeMutableAudioBufferListPointer(outData)
    if abl.count == 1 && abl[0].mNumberChannels == 2, let p = abl[0].mData?.assumingMemoryBound(to: Float.self) {
        padaudio_ring_pop_and_process_interleaved(p, abl[0].mDataByteSize / UInt32(2 * MemoryLayout<Float>.size))
    } else if abl.count >= 2, let l = abl[0].mData?.assumingMemoryBound(to: Float.self), let r = abl[1].mData?.assumingMemoryBound(to: Float.self) {
        padaudio_ring_pop_and_process_planar(l, r, min(abl[0].mDataByteSize, abl[1].mDataByteSize) / UInt32(MemoryLayout<Float>.size))
    } else { for b in abl { if let p = b.mData { memset(p, 0, Int(b.mDataByteSize)) } } }
    return noErr
}

final class PadAudioEngine {
    var onStatus: ((String) -> Void)?
    private var running = false, enabled = true, silentTicks = 0
    private var lastFrames: UInt64 = 0
    private var spkID: AudioDeviceID = kAudioObjectUnknown, tapID: AudioObjectID = kAudioObjectUnknown, aggID: AudioObjectID = kAudioObjectUnknown
    private var spkProc: AudioDeviceIOProcID?, tapProc: AudioDeviceIOProcID?, timer: Timer?

    func setEnabled(_ on: Bool) { enabled = on; if !on { stopTap(); onStatus?("Bypassed (EQ off)") } else { evaluate() } }
    func start() { evaluate(); timer = Timer.scheduledTimer(withTimeInterval: 0.75, repeats: true) { [weak self] _ in self?.evaluate() } }
    func stop() { timer?.invalidate(); timer = nil; stopTap() }

    private func evaluate() {
        guard enabled else { return }
        let dev = defaultOutDev()
        guard dev != kAudioObjectUnknown else { stopTap(); onStatus?("No output device"); return }
        let uid = getStringProp(dev, kAudioDevicePropertyDeviceUID) ?? ""
        guard uid == kSpeakerUID else { stopTap(); onStatus?("Auto-bypassed (\(getStringProp(dev, kAudioObjectPropertyName) ?? uid))"); return }
        if running {
            var m = PadAudioMeters(); padaudio_dsp_get_meters(&m); let p = padaudio_dsp_get_params()
            if p.standby_on != 0 && m.input_rms_db < -62.0 {
                silentTicks += 1
                if silentTicks >= max(2, Int(ceil(Double(p.standby_ms) / 750.0))) { stopTap(); onStatus?("Standby (idle — 0% CPU, zero hiss)"); return }
            } else { silentTicks = 0 }
            if m.frames_processed != lastFrames {
                lastFrames = m.frames_processed
                onStatus?(String(format: "Active on Iceland Speakers  (In %.0f dB  Out %.0f dB  GR %.1f dB)", m.input_rms_db, m.output_rms_db, m.gain_reduction_db))
            }
            return
        }
        if isPlayingOn(dev) { startTap(dev) } else { onStatus?("Standby (listening for speaker playback)") }
    }

    private func startTap(_ devID: AudioDeviceID) {
        guard #available(macOS 14.2, *) else { onStatus?("Requires macOS 14.2+"); return }
        var ra = AudioObjectPropertyAddress(mSelector: kAudioDevicePropertyNominalSampleRate, mScope: kAudioObjectPropertyScopeGlobal, mElement: kAudioObjectPropertyElementMain)
        var sr: Float64 = 48000.0; var sz = UInt32(MemoryLayout<Float64>.size)
        _ = AudioObjectGetPropertyData(devID, &ra, 0, nil, &sz, &sr); if sr < 8000.0 { sr = 48000.0 }
        let saved = padaudio_dsp_get_params(); padaudio_dsp_init(sr); padaudio_dsp_set_params(saved); padaudio_ring_reset()
        var outP: AudioDeviceIOProcID?
        guard AudioDeviceCreateIOProcID(devID, paSpkOut, nil, &outP) == noErr, let op = outP, AudioDeviceStart(devID, op) == noErr else {
            if let op = outP { AudioDeviceDestroyIOProcID(devID, op) }; onStatus?("Speaker IOProc start failed"); return
        }
        let selfObj = selfProcObj()
        guard selfObj != kAudioObjectUnknown else { AudioDeviceStop(devID, op); AudioDeviceDestroyIOProcID(devID, op); return }
        let desc = CATapDescription(stereoGlobalTapButExcludeProcesses: [selfObj])
        desc.name = "PadAudio Speaker EQ Tap"; desc.isPrivate = true; desc.muteBehavior = .mutedWhenTapped
        var newTap: AudioObjectID = kAudioObjectUnknown
        guard AudioHardwareCreateProcessTap(desc, &newTap) == noErr, newTap != kAudioObjectUnknown else {
            AudioDeviceStop(devID, op); AudioDeviceDestroyIOProcID(devID, op); onStatus?("Process Tap unavailable"); return
        }
        let tapUID = getStringProp(newTap, kAudioTapPropertyUID) ?? desc.uuid.uuidString
        let aggDict: [String: Any] = [
            kAudioAggregateDeviceNameKey: "PadAudio EQ Bridge",
            kAudioAggregateDeviceUIDKey: "org.iceland.padaudio.agg.\(UUID().uuidString)",
            kAudioAggregateDeviceIsPrivateKey: NSNumber(value: 1),
            kAudioAggregateDeviceIsStackedKey: NSNumber(value: 0),
            kAudioAggregateDeviceTapAutoStartKey: NSNumber(value: 0),
            kAudioAggregateDeviceClockDeviceKey: kSpeakerUID,
            kAudioAggregateDeviceTapListKey: [[kAudioSubTapUIDKey: tapUID, kAudioSubTapDriftCompensationKey: NSNumber(value: 1)]]
        ]
        var newAgg: AudioObjectID = kAudioObjectUnknown
        guard AudioHardwareCreateAggregateDevice(aggDict as CFDictionary, &newAgg) == noErr, newAgg != kAudioObjectUnknown else {
            AudioHardwareDestroyProcessTap(newTap); AudioDeviceStop(devID, op); AudioDeviceDestroyIOProcID(devID, op); return
        }
        var inP: AudioDeviceIOProcID?
        guard AudioDeviceCreateIOProcID(newAgg, paTapIn, nil, &inP) == noErr, let ip = inP, AudioDeviceStart(newAgg, ip) == noErr else {
            if let ip = inP { AudioDeviceDestroyIOProcID(newAgg, ip) }
            AudioHardwareDestroyAggregateDevice(newAgg); AudioHardwareDestroyProcessTap(newTap)
            AudioDeviceStop(devID, op); AudioDeviceDestroyIOProcID(devID, op); return
        }
        spkID = devID; spkProc = op; tapID = newTap; aggID = newAgg; tapProc = ip; running = true; silentTicks = 0
        onStatus?("Active on Iceland Speakers")
    }

    private func stopTap() {
        if let ip = tapProc, aggID != kAudioObjectUnknown { AudioDeviceStop(aggID, ip); AudioDeviceDestroyIOProcID(aggID, ip) }
        tapProc = nil
        if aggID != kAudioObjectUnknown { AudioHardwareDestroyAggregateDevice(aggID); aggID = kAudioObjectUnknown }
        if tapID != kAudioObjectUnknown { AudioHardwareDestroyProcessTap(tapID); tapID = kAudioObjectUnknown }
        if let op = spkProc, spkID != kAudioObjectUnknown { AudioDeviceStop(spkID, op); AudioDeviceDestroyIOProcID(spkID, op) }
        spkProc = nil; spkID = kAudioObjectUnknown; running = false; silentTicks = 0; padaudio_ring_reset()
    }
}

final class AppDelegate: NSObject, NSApplicationDelegate {
    private var window: NSWindow!
    private let engine = PadAudioEngine()
    private var params = PadAudioParams()
    private var enableChk: NSButton!, presetPop: NSPopUpButton!, statusLbl: NSTextField!
    private var bandSliders: [NSSlider] = [], bandValLbls: [NSTextField] = []
    private var preampSlider: NSSlider!, preampLbl: NSTextField!, hpfSlider: NSSlider!, hpfLbl: NSTextField!
    private var widthSlider: NSSlider!, widthLbl: NSTextField!, limiterChk: NSButton!, standbyChk: NSButton!

    func applicationDidFinishLaunching(_ n: Notification) {
        if !padaudio_load_cfg(PADAUDIO_CFG_PATH, &params) { padaudio_default_params(&params) }
        padaudio_dsp_init(48000.0); padaudio_dsp_set_params(params)
        buildWindow(); syncUI()
        engine.onStatus = { [weak self] t in DispatchQueue.main.async { self?.statusLbl.stringValue = t } }
        engine.setEnabled(params.enabled != 0); engine.start()
    }
    func applicationWillTerminate(_ n: Notification) { engine.stop() }
    func applicationShouldTerminateAfterLastWindowClosed(_ s: NSApplication) -> Bool { true }

    private func buildWindow() {
        window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 680, height: 470), styleMask: [.titled, .closable, .miniaturizable], backing: .buffered, defer: false)
        window.title = "PadAudio — OnePlus Pad 4 EQ"; window.center(); let v = window.contentView!
        enableChk = NSButton(checkboxWithTitle: "Enable Live 7-Band EQ & DSP", target: self, action: #selector(onChange))
        enableChk.frame = NSRect(x: 20, y: 428, width: 240, height: 22); v.addSubview(enableChk)
        let pL = NSTextField(labelWithString: "Preset:"); pL.frame = NSRect(x: 340, y: 430, width: 52, height: 18); v.addSubview(pL)
        presetPop = NSPopUpButton(frame: NSRect(x: 394, y: 425, width: 175, height: 26))
        for i in 0..<Int(padaudio_preset_count()) { presetPop.addItem(withTitle: String(cString: padaudio_preset_name(Int32(i)))) }
        presetPop.target = self; presetPop.action = #selector(onPreset); v.addSubview(presetPop)
        let rb = NSButton(title: "Reset", target: self, action: #selector(onReset)); rb.frame = NSRect(x: 580, y: 424, width: 80, height: 28); v.addSubview(rb)
        statusLbl = NSTextField(labelWithString: "Standby"); statusLbl.frame = NSRect(x: 20, y: 398, width: 640, height: 18)
        statusLbl.textColor = .secondaryLabelColor; statusLbl.font = .systemFont(ofSize: 12); v.addSubview(statusLbl)
        let eqBox = NSBox(frame: NSRect(x: 20, y: 176, width: 640, height: 210)); eqBox.title = "7-Band Parametric EQ (-12 dB to +12 dB)"; let ev = eqBox.contentView!
        let colW: CGFloat = 620.0 / 7.0
        for i in 0..<7 {
            let x = 10 + CGFloat(i) * colW
            let vl = NSTextField(labelWithString: "0.0 dB"); vl.alignment = .center; vl.font = .monospacedDigitSystemFont(ofSize: 11, weight: .medium)
            vl.frame = NSRect(x: x, y: 158, width: colW, height: 16); ev.addSubview(vl); bandValLbls.append(vl)
            let sl = NSSlider(value: 0, minValue: -12, maxValue: 12, target: self, action: #selector(onBand(_:)))
            sl.isVertical = true; sl.tag = i; sl.frame = NSRect(x: x + colW * 0.5 - 12, y: 28, width: 24, height: 126); ev.addSubview(sl); bandSliders.append(sl)
            let fl = NSTextField(labelWithString: kBandLabels[i]); fl.alignment = .center; fl.font = .systemFont(ofSize: 11)
            fl.frame = NSRect(x: x, y: 6, width: colW, height: 16); ev.addSubview(fl)
        }
        v.addSubview(eqBox)
        let adv = NSBox(frame: NSRect(x: 20, y: 20, width: 640, height: 144)); adv.title = "Enhancement & Speaker Protection"; let av = adv.contentView!
        let t1 = NSTextField(labelWithString: "Preamp:"); t1.frame = NSRect(x: 16, y: 92, width: 95, height: 18); av.addSubview(t1)
        preampSlider = NSSlider(value: 0, minValue: -12, maxValue: 9, target: self, action: #selector(onChange)); preampSlider.frame = NSRect(x: 115, y: 90, width: 390, height: 22); av.addSubview(preampSlider)
        preampLbl = NSTextField(labelWithString: "0.0 dB"); preampLbl.frame = NSRect(x: 520, y: 92, width: 95, height: 18); av.addSubview(preampLbl)
        let t2 = NSTextField(labelWithString: "High-Pass:"); t2.frame = NSRect(x: 16, y: 64, width: 95, height: 18); av.addSubview(t2)
        hpfSlider = NSSlider(value: 35, minValue: 0, maxValue: 150, target: self, action: #selector(onChange)); hpfSlider.frame = NSRect(x: 115, y: 62, width: 390, height: 22); av.addSubview(hpfSlider)
        hpfLbl = NSTextField(labelWithString: "35 Hz"); hpfLbl.frame = NSRect(x: 520, y: 64, width: 95, height: 18); av.addSubview(hpfLbl)
        let t3 = NSTextField(labelWithString: "Stereo Width:"); t3.frame = NSRect(x: 16, y: 36, width: 95, height: 18); av.addSubview(t3)
        widthSlider = NSSlider(value: 1.15, minValue: 0.5, maxValue: 1.8, target: self, action: #selector(onChange)); widthSlider.frame = NSRect(x: 115, y: 34, width: 390, height: 22); av.addSubview(widthSlider)
        widthLbl = NSTextField(labelWithString: "1.15x"); widthLbl.frame = NSRect(x: 520, y: 36, width: 95, height: 18); av.addSubview(widthLbl)
        limiterChk = NSButton(checkboxWithTitle: "Soft peak limiter (-0.5 dBFS)", target: self, action: #selector(onChange)); limiterChk.frame = NSRect(x: 16, y: 8, width: 250, height: 20); av.addSubview(limiterChk)
        standbyChk = NSButton(checkboxWithTitle: "Auto-standby after 1.5 s silence (0% idle CPU)", target: self, action: #selector(onChange)); standbyChk.frame = NSRect(x: 270, y: 8, width: 360, height: 20); av.addSubview(standbyChk)
        v.addSubview(adv); window.makeKeyAndOrderFront(nil); NSApp.activate(ignoringOtherApps: true)
    }
    private func getB(_ i: Int) -> Float { withUnsafePointer(to: params.band_db) { $0.withMemoryRebound(to: Float.self, capacity: 7) { $0[i] } } }
    private func setB(_ i: Int, _ val: Float) { withUnsafeMutablePointer(to: &params.band_db) { $0.withMemoryRebound(to: Float.self, capacity: 7) { $0[i] = val } } }
    private func syncUI() {
        enableChk.state = params.enabled != 0 ? .on : .off
        if params.preset_index >= 0 && params.preset_index < padaudio_preset_count() { presetPop.selectItem(at: Int(params.preset_index)) }
        for i in 0..<7 { let d = getB(i); bandSliders[i].doubleValue = Double(d); bandValLbls[i].stringValue = String(format: "%+.1f dB", d) }
        preampSlider.doubleValue = Double(params.preamp_db); preampLbl.stringValue = String(format: "%+.1f dB", params.preamp_db)
        hpfSlider.doubleValue = Double(params.hpf_hz); hpfLbl.stringValue = params.hpf_hz < 25 ? "Off" : String(format: "%.0f Hz", params.hpf_hz)
        widthSlider.doubleValue = Double(params.stereo_width); widthLbl.stringValue = String(format: "%.2fx", params.stereo_width)
        limiterChk.state = params.limiter_on != 0 ? .on : .off; standbyChk.state = params.standby_on != 0 ? .on : .off
    }
    private func apply() { padaudio_dsp_set_params(params); _ = padaudio_save_cfg(PADAUDIO_CFG_PATH, &params); engine.setEnabled(params.enabled != 0); syncUI() }
    @objc private func onPreset() { padaudio_preset_params(Int32(presetPop.indexOfSelectedItem), &params); apply() }
    @objc private func onReset() { padaudio_default_params(&params); apply() }
    @objc private func onBand(_ s: NSSlider) { setB(s.tag, Float(s.doubleValue)); params.preset_index = -1; apply() }
    @objc private func onChange() {
        params.enabled = enableChk.state == .on ? 1 : 0; params.preamp_db = Float(preampSlider.doubleValue)
        let h = Float(hpfSlider.doubleValue); params.hpf_hz = h < 25 ? 0 : h
        params.stereo_width = Float(widthSlider.doubleValue)
        params.limiter_on = limiterChk.state == .on ? 1 : 0; params.standby_on = standbyChk.state == .on ? 1 : 0
        apply()
    }
}
let app = NSApplication.shared; app.setActivationPolicy(.regular)
let delegate = AppDelegate(); app.delegate = delegate; app.run()
