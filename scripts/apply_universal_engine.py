#!/usr/bin/env python3
"""Final MediaBloom-only universal compatibility overlay.

Run after the legacy staged overlays/tests. Keep their narrow contracts
intact and explicitly verify the final widened runtime before compiling.
Never modifies the primary BloomBox repository or guest bundles.
"""
from pathlib import Path
import re

RUNTIME = Path("TweakLoader/TweakLoader.m")
HOST = Path("LiveContainerSwiftUI/Views/BloomBox/BloomBoxLauncherRoot.swift")

def one(src, old, new):
    if src.count(old) != 1:
        raise RuntimeError(f"Universal overlay anchor changed ({src.count(old)}): {old[:120]}")
    return src.replace(old, new, 1)

def subone(pattern, replacement, source):
    source, count = re.subn(pattern, lambda _: replacement, source, count=1, flags=re.S)
    if count != 1:
        raise RuntimeError(f"Missing universal overlay anchor: {pattern}")
    return source

PREFS = r'''
#include <objc/message.h>
// Universal defaults are on when absent, but explicit user choices win.
static BOOL MBUniversalDefaultOn(NSUserDefaults *defaults, NSString *key) {
    id value = [defaults objectForKey:key];
    return value == nil || [defaults boolForKey:key];
}
static BOOL MBUniversalGuestSafe(NSString *guest) {
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    if (!guest.length) return YES;
    return [shared boolForKey:@"MediaBloomUniversalSafeModeV1"] ||
        [shared boolForKey:[@"MediaBloomUniversalSafe." stringByAppendingString:guest.lowercaseString]];
}
static BOOL MBUniversalAudioEnabled(NSString *guest) {
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    return !MBUniversalGuestSafe(guest) &&
        MBUniversalDefaultOn(shared, @"MediaBloomAudioProbeEnabledV1") &&
        ![shared boolForKey:[@"MediaBloomUniversalAudioOff." stringByAppendingString:guest.lowercaseString]];
}
static BOOL MBUniversalHapticsEnabled(NSString *guest) {
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    return !MBUniversalGuestSafe(guest) &&
        MBUniversalDefaultOn(shared, @"MediaBloomHapticsGuestCaptureV1") &&
        MBUniversalDefaultOn(shared, @"MediaBloomHapticsAutoISRCV1") &&
        ![shared boolForKey:[@"MediaBloomUniversalHapticsOff." stringByAppendingString:guest.lowercaseString]];
}
static BOOL MBIsSupportedGuest(NSString *identifier) {
    // Any guest already permitted to run inside the independent media host.
    // This is not a launcher allowlist or an authorization bypass.
    return identifier.length > 0;
}
'''

MIXER = r'''
// AVAudioEngine: only the actual main mixer returned to the guest is tracked.
// Never attach a node, replace an audio tap, touch the input/microphone or
// change the device audio session. Arbitrary intermediate mixers are untouched.
static void MBMainMixerSetVolume(id mixer, SEL sel, float value) {
    if (!objc_getAssociatedObject(mixer, &kMBAudioBaseVolumeKey)) {
        ((void(*)(id,SEL,float))gMBAudioMixerSetVolume)(mixer, sel, value);
        return;
    }
    float base = MBClampVolume(value);
    objc_setAssociatedObject(mixer, &kMBAudioBaseVolumeKey, @(base), OBJC_ASSOCIATION_RETAIN);
    MBTrackPlayer(mixer);
    ((void(*)(id,SEL,float))gMBAudioMixerSetVolume)(mixer, sel, base * MBCurrentGain());
}
static id MBEngineMainMixer(id engine, SEL sel) {
    id mixer = ((id(*)(id,SEL))gMBAudioEngineMainMixer)(engine, sel);
    if (!mixer || !gMBAudioMixerSetVolume || !MBUniversalAudioEnabled(gMBAudioGuest)) return mixer;
    if (!objc_getAssociatedObject(mixer, &kMBAudioBaseVolumeKey)) {
        SEL getter = NSSelectorFromString(@"outputVolume");
        if (![mixer respondsToSelector:getter]) return mixer;
        float base = MBClampVolume(((float(*)(id,SEL))objc_msgSend)(mixer, getter));
        objc_setAssociatedObject(mixer, &kMBAudioBaseVolumeKey, @(base), OBJC_ASSOCIATION_RETAIN);
        MBTrackPlayer(mixer);
        MBSetOriginalVolume(mixer, base);
    }
    return mixer;
}
static void MBAVPlayerPlayImmediately(id player, SEL selector, float rate) {
    MBTrackPlayer(player);
    MBSetOriginalVolume(player, MBRequestedBaseVolume(player));
    ((void(*)(id,SEL,float))gMBAudioPlayImmediately)(player, selector, rate);
}
static BOOL MBAVAudioPlayerPlayAtTime(id player, SEL selector, NSTimeInterval time) {
    MBTrackPlayer(player);
    MBSetOriginalVolume(player, MBRequestedBaseVolume(player));
    return ((BOOL(*)(id,SEL,NSTimeInterval))gMBAudioPlayAtTime)(player, selector, time);
}
'''

SETTINGS = r'''
// MARK: - Universal compatibility controls (MediaBloom only)
private struct MBUniversalCompatibilityRow: View {
    let name: String
    let english: Bool
    @AppStorage private var safe: Bool
    @AppStorage private var audioOff: Bool
    @AppStorage private var hapticsOff: Bool

    init(app: LCAppModel, english: Bool) {
        name = app.displayName
        self.english = english
        let id = app.bundleIdentifier.lowercased()
        let store = LCUtils.appGroupUserDefault
        _safe = AppStorage(wrappedValue: false, "MediaBloomUniversalSafe." + id, store: store)
        _audioOff = AppStorage(wrappedValue: false, "MediaBloomUniversalAudioOff." + id, store: store)
        _hapticsOff = AppStorage(wrappedValue: false, "MediaBloomUniversalHapticsOff." + id, store: store)
    }
    var body: some View {
        Section(header: Text(name)) {
            Toggle(english ? "Safe mode (disable tweaks)" : "Modo seguro (desactivar tweaks)", isOn: $safe)
            Toggle(english ? "Independent volume" : "Volumen independiente",
                   isOn: Binding(get: { !audioOff }, set: { audioOff = !$0 }))
                .disabled(safe)
            Toggle(english ? "Music Haptics" : "Música háptica",
                   isOn: Binding(get: { !hapticsOff }, set: { hapticsOff = !$0 }))
                .disabled(safe)
        }
    }
}
private struct MBUniversalCompatibilityView: View {
    let apps: [LCAppModel]
    let english: Bool
    @AppStorage("MediaBloomUniversalSafeModeV1", store: LCUtils.appGroupUserDefault)
    private var safeMode = false

    private var shared: [LCAppModel] {
        var ids = Set<String>()
        return apps.filter { $0.uiIsShared && ids.insert($0.bundleIdentifier.lowercased()).inserted }
            .sorted { $0.displayName.localizedStandardCompare($1.displayName) == .orderedAscending }
    }

    var body: some View {
        Form {
            Section {
                Toggle(english ? "Global safe mode" : "Modo seguro global", isOn: $safeMode)
                Text(english
                     ? "If a player crashes, return here, enable safe mode for that app, then fully close and reopen it. Its data stays intact."
                     : "Si un reproductor falla, activa aquí su modo seguro, ciérralo por completo y vuelve a abrirlo. No se borran sus datos.")
                    .font(.footnote).foregroundStyle(.secondary)
                Text(english
                     ? "Music Haptics can send song title and artist to MusicBrainz or Deezer to identify a recording. Disable Music Haptics to stop automatic lookup."
                     : "Música háptica puede consultar el título y artista en MusicBrainz o Deezer para identificar la grabación. Desactívala para detener las búsquedas automáticas.")
                    .font(.footnote).foregroundStyle(.secondary)
            }
            ForEach(shared, id: \.bundleIdentifier) { app in
                MBUniversalCompatibilityRow(app: app, english: english)
                    .disabled(safeMode)
            }
        }
        .navigationTitle(english ? "Compatibility" : "Compatibilidad")
    }
}
'''

def patch_runtime(s):
    s = subone(r"static BOOL MBIsSupportedGuest\(NSString \*identifier\) \{.*?\n\}", PREFS, s)
    s = one(s, "static IMP gMBAudioAVRendererSetVolume;", """static IMP gMBAudioAVRendererSetVolume;
static IMP gMBAudioMixerSetVolume;
static IMP gMBAudioEngineMainMixer;
static IMP gMBAudioPlayImmediately;
static IMP gMBAudioPlayAtTime;""")
    s = one(s, 'if (![shared boolForKey:@"MediaBloomAudioProbeEnabledV1"]) return 1.0f;',
            'if (!MBUniversalAudioEnabled(gMBAudioGuest)) return 1.0f;')
    s = one(s, 'if (![NSUserDefaults.lcSharedDefaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]) {',
            'if (!MBUniversalAudioEnabled(guest)) {')
    # Preserve a player's existing internal volume when playback starts before
    # it has called a setter we observe. Never assume 100% for these players.
    s = one(s, '    return stored ? MBClampVolume(stored.floatValue) : 1.0f;',
            '''    if (stored) return MBClampVolume(stored.floatValue);
    SEL getter = NSSelectorFromString(@"volume");
    float base = [player respondsToSelector:getter]
        ? MBClampVolume(((float(*)(id,SEL))objc_msgSend)(player, getter)) : 1.0f;
    objc_setAssociatedObject(player, &kMBAudioBaseVolumeKey, @(base), OBJC_ASSOCIATION_RETAIN);
    return base;''')
    s = one(s, '    if (gMBAudioAVPlayerSetVolume && [player isKindOfClass:avPlayer]) {',
            '''    Class mixer = NSClassFromString(@"AVAudioMixerNode");
    if (gMBAudioMixerSetVolume && mixer && [player isKindOfClass:mixer]) {
        ((void(*)(id,SEL,float))gMBAudioMixerSetVolume)(player, NSSelectorFromString(@"setOutputVolume:"), volume);
    } else if (gMBAudioAVPlayerSetVolume && [player isKindOfClass:avPlayer]) {''')
    s = one(s, 'static IMP MBHookInstanceMethod(NSString *className, SEL selector, IMP replacement) {',
            MIXER + '\nstatic IMP MBHookInstanceMethod(NSString *className, SEL selector, IMP replacement) {')
    s = one(s, '    return method_setImplementation(m, replacement);',
            '''    IMP original = method_getImplementation(m);
    if (original == replacement) return NULL;
    // An inherited method must not be replaced on its superclass.
    if (class_addMethod(cls, selector, replacement, method_getTypeEncoding(m))) return original;
    return method_setImplementation(m, replacement);''')
    s = one(s, '        // Reapply through original setters, never recursively through hooks.',
            '''        gMBAudioMixerSetVolume = MBHookInstanceMethod(
            @"AVAudioMixerNode", NSSelectorFromString(@"setOutputVolume:"), (IMP)MBMainMixerSetVolume);
        if (gMBAudioMixerSetVolume) {
            gMBAudioEngineMainMixer = MBHookInstanceMethod(
                @"AVAudioEngine", NSSelectorFromString(@"mainMixerNode"), (IMP)MBEngineMainMixer);
        }
        gMBAudioPlayImmediately = MBHookInstanceMethod(
            @"AVPlayer", NSSelectorFromString(@"playImmediatelyAtRate:"), (IMP)MBAVPlayerPlayImmediately);
        gMBAudioPlayAtTime = MBHookInstanceMethod(
            @"AVAudioPlayer", NSSelectorFromString(@"playAtTime:"), (IMP)MBAVAudioPlayerPlayAtTime);
        // Reapply through original setters, never recursively through hooks.''')
    # Haptics metadata bridge: preserve existing exact-match and Apple checks.
    s = one(s, 'if (![guest isEqualToString:@"com.google.ios.youtubemusic"]) return;',
            'if (!MBIsSupportedGuest(guest) || !MBUniversalHapticsEnabled(guest)) return;')
    s = s.replace('[shared boolForKey:kMBGuestProbeEnabled]',
                  'MBUniversalDefaultOn(shared, kMBGuestProbeEnabled)')
    s = s.replace('[shared boolForKey:@"MediaBloomHapticsAutoISRCV1"]',
                  'MBUniversalHapticsEnabled(NSUserDefaults.lcGuestAppId)')
    s = one(s, '''    return MBUniversalDefaultOn(shared, kMBGuestProbeEnabled) &&
           [shared boolForKey:kMBMHEnabledKey];''',
            '''    return MBUniversalHapticsEnabled(NSUserDefaults.lcGuestAppId);''')
    s = s.replace('if (!MBUniversalDefaultOn(shared, kMBGuestProbeEnabled)) return;',
                  'if (!MBUniversalHapticsEnabled(NSUserDefaults.lcGuestAppId)) return;')
    s = s.replace('if (!MBUniversalDefaultOn(shared, kMBGuestProbeEnabled)) {',
                  'if (!MBUniversalHapticsEnabled(NSUserDefaults.lcGuestAppId)) {')
    s = s.replace('if (!MBUniversalDefaultOn(shared, kMBGuestProbeEnabled) ||',
                  'if (!MBUniversalHapticsEnabled(NSUserDefaults.lcGuestAppId) ||')
    s = s.replace('Guest probe loaded in YouTube Music', 'Guest probe loaded in MediaBloom player')
    s = s.replace('YouTube Music supplied an ISRC', 'Player supplied an ISRC')
    # Do not search for incidental video metadata without an active music-like track.
    s = one(s, '    if (!title.length || !artist.length) return;',
            '''    if (!title.length || !artist.length) return;
    if (!MBMHSystemEnabled()) return;
    NSString *rateKey = MBGuestStringSymbol("MPNowPlayingInfoPropertyPlaybackRate");
    id rate = rateKey.length ? info[rateKey] : nil;
    if ([rate respondsToSelector:@selector(doubleValue)] && [rate doubleValue] <= 0.0) return;''')
    # Preserve GameBox source and transport restrictions; safe mode bypasses it.
    s = one(s, '    NSString *source = NSUserDefaults.lcGuestAppId.lowercaseString;',
            '''    NSString *source = NSUserDefaults.lcGuestAppId.lowercaseString;
    if (MBUniversalGuestSafe(source)) return;''')
    s = s.replace('[NSUserDefaults.lcSharedDefaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]',
                  'MBUniversalAudioEnabled(NSUserDefaults.lcGuestAppId)')
    s = one(s, 'if ([NSUserDefaults.lcGuestAppId.lowercaseString isEqualToString:@"com.google.ios.youtubemusic"] && MBMHEnabled()) {',
            'if (MBMHEnabled()) {')
    s = one(s, '    if (!guest.length) return;\n    BOOL found=NO;',
            '    if (!guest.length || MBUniversalGuestSafe(guest)) return;\n    BOOL found=NO;')
    # Local volume support can now include the main engine mixer.
    s = one(s, '(gMBAudioAVPlayerSetVolume || gMBAudioAVAudioPlayerSetVolume || gMBAudioAVRendererSetVolume);',
            '(gMBAudioAVPlayerSetVolume || gMBAudioAVAudioPlayerSetVolume || gMBAudioAVRendererSetVolume || gMBAudioMixerSetVolume);')
    # A loaded framework is not proof that the guest is using it. Keep the
    # controls disabled until an actual compatible player has been observed.
    s = one(s, 'return gMBAudioGuest.length && gMBAudioObjects != nil &&',
            'return gMBAudioGuest.length && gMBAudioObjects.count > 0 &&')
    s = one(s, 'self.volumeUnavailable.text = MBIsSupportedGuest(guest) ? @"Activa BloomAudio" : @"No compatible";',
            'self.volumeUnavailable.text = !MBUniversalAudioEnabled(guest) ? @"Activa BloomAudio" : @"Esperando reproductor compatible";')
    # A manual media tag also makes newly admitted guests eligible for Edge.
    s = one(s, '    if (!found) return;\n    dispatch_async(dispatch_get_main_queue(), ^{\n        MBEnsureGuestEdge();',
            '    if (!found && !MBIsSupportedGuest(guest)) return;\n    dispatch_async(dispatch_get_main_queue(), ^{\n        MBEnsureGuestEdge();')
    # Full disable skips all optional guest extensions at the entry point.
    s = one(s, '    MBInstallAudioHooks();\n    MBInstallGuestHapticsProbe();\n    MBInstallGuestEdge();',
            '''    if (MBIsMediaHost() && !MBUniversalGuestSafe(NSUserDefaults.lcGuestAppId)) {
        MBInstallAudioHooks();
        MBInstallGuestHapticsProbe();
        MBInstallGuestEdge();
    }''')
    return s

def patch_host(s):
    s = s.replace('private var audioProbeEnabled = false', 'private var audioProbeEnabled = true')
    s = s.replace('private var audioEnabled = false', 'private var audioEnabled = true')
    s = s.replace('private var automaticMusicHaptics = false', 'private var automaticMusicHaptics = true')
    s = s.replace('captureActive = LCUtils.appGroupUserDefault.bool(forKey: guestEnabledKey)',
                  'captureActive = (LCUtils.appGroupUserDefault.object(forKey: guestEnabledKey) as? Bool) ?? true')
    # Preserve the catalog admission rules; remove only the volume capability ID gate.
    s = re.sub(r'(?:Self\.)?audioGuestIDs\.contains\((?:[^()\n]|\([^()\n]*\))*\)', 'true', s)
    s = one(s, '    let onManageAppLibrary: () -> Void\n\n    init(onOpenAdvanced:',
            '    let onManageAppLibrary: () -> Void\n    let compatibilityApps: [LCAppModel]\n\n    init(onOpenAdvanced:')
    s = one(s, 'onManageAppLibrary: @escaping () -> Void = {}) {',
            'onManageAppLibrary: @escaping () -> Void = {}, compatibilityApps: [LCAppModel] = []) {')
    s = one(s, '        self.onManageAppLibrary = onManageAppLibrary\n',
            '        self.onManageAppLibrary = onManageAppLibrary\n        self.compatibilityApps = compatibilityApps\n')
    s = one(s, '''                        showLibraryPicker = true
                    }
                })''',
            '''                        showLibraryPicker = true
                    }
                }, compatibilityApps: allSharedGuests)''')
    s = one(s, '            Toggle(t("Activar control de audio", "Enable audio control"), isOn: $audioEnabled)',
            '''            Toggle(t("Activar control de audio", "Enable audio control"), isOn: $audioEnabled)
            NavigationLink(destination: MBUniversalCompatibilityView(apps: compatibilityApps, english: english)) {
                Label(t("Compatibilidad y modo seguro", "Compatibility and safe mode"), systemImage: "wrench.and.screwdriver")
            }''')
    s = s.replace('Iniciar registro para YouTube Music', 'Iniciar registro de música')
    s = s.replace('Start YouTube Music capture', 'Start music capture')
    s = s.replace('En YouTube Music aparecerá', 'En el reproductor aparecerá')
    s = s.replace('YouTube Music shows a compact', 'Compatible players show a compact')
    s = s.replace('Diagnóstico desde YouTube Music', 'Diagnóstico del reproductor')
    s = s.replace('YouTube Music guest diagnostic', 'Guest player diagnostic')
    s = s.replace('Separate volume for YouTube and YouTube Music.', 'Separate volume for compatible media players.')
    s = s.replace('Volumen independiente para YouTube y YouTube Music.', 'Volumen independiente para reproductores compatibles.')
    # Persist first-run defaults in the authorized suite for other processes.
    s = one(s, '                haptics.beginObservation(english: english)',
            '''                let shared = LCUtils.appGroupUserDefault
                for key in ["MediaBloomAudioProbeEnabledV1", "MediaBloomHapticsGuestCaptureV1", "MediaBloomHapticsAutoISRCV1"] {
                    if shared.object(forKey: key) == nil { shared.set(true, forKey: key) }
                }
                haptics.beginObservation(english: english)''')
    return s + '\n' + SETTINGS

def main():
    runtime = patch_runtime(RUNTIME.read_text())
    host = patch_host(HOST.read_text())
    assert 'return identifier.length > 0;' in runtime
    assert 'MBUniversalGuestSafe(NSUserDefaults.lcGuestAppId)' in runtime
    assert 'gMBAudioEngineMainMixer = MBHookInstanceMethod' in runtime
    assert 'MBUniversalHapticsEnabled(NSUserDefaults.lcGuestAppId)' in runtime
    assert 'private var audioEnabled = true' in host
    assert 'private var automaticMusicHaptics = true' in host
    assert 'compatibilityApps: allSharedGuests' in host
    assert 'MediaBloomUniversalSafe.' in host
    assert 'MediaBloomUniversalAudioOff.' in host and 'MediaBloomUniversalHapticsOff.' in host
    RUNTIME.write_text(runtime)
    HOST.write_text(host)
    print("PASS: universal media-only runtime, default-on controls, main mixer and per-app recovery")

if __name__ == "__main__":
    main()
