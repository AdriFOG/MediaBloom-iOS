#!/usr/bin/env python3
"""MediaBloom-only wallpaper, independent master and per-guest volume integration.

Apply after apply_reference_ui.py, before Control Center installation. Patches the
pinned engine in a disposable CI checkout. Never alters the parent BloomBox repo.
"""
from pathlib import Path

HOST = Path('LiveContainerSwiftUI/Views/BloomBox/BloomBoxLauncherRoot.swift')
RUNTIME = Path('TweakLoader/TweakLoader.m')
APPEARANCE = Path('../media-tools/ui/MediaBloomAppearance.swift')
MARK = '// MARK: - MediaBloom independent wallpaper, palette and per-app gain'

# Known supported multimedia bundle IDs, not a blanket tweak for game guests.
MEDIA_IDS = [
    'com.google.ios.youtube', 'com.google.ios.youtubemusic',
    'com.spotify.client', 'com.amazon.mp3', 'com.soundcloud.touchapp',
    'com.deezer.deezer', 'com.tidal', 'com.apple.music',
    'com.netflix.netflix', 'com.amazon.aiv', 'com.twitch.twitch',
    'tv.twitch', 'org.videolan.vlc-ios', 'com.plexapp.plex',
    'com.firecore.infuse', 'com.disney.disneyplus',
]


def replace_once(src, before, after, what):
    count = src.count(before)
    if count != 1:
        raise RuntimeError(f'{what}: expected one anchor; got {count}')
    return src.replace(before, after, 1)


def apply():
    text = HOST.read_text(encoding='utf-8')
    if MARK in text or 'struct MBReferenceTheme' in text:
        raise RuntimeError('MediaBloom customization already applied')
    if 'MediaBloomReferenceView(model: model, allSharedGuests: apps)' not in text:
        raise RuntimeError('Reference music layouts must be installed first')

    ids = '\n'.join('        "' + value + '",' for value in MEDIA_IDS)
    text = replace_once(text,
        '''    private static let audioGuestIDs: Set<String> = [
        "com.google.ios.youtube", "com.google.ios.youtubemusic"
    ]''',
        '    private static let audioGuestIDs: Set<String> = [\n' + ids + '\n    ]',
        'host supported media catalog')

    # The UI may configure an eligible guest before it plays. The in-guest
    # Edge still requires a real player before enabling live controls.
    catalog_anchor = '    private var mediaApps: [LCAppModel] {'
    text = replace_once(text, catalog_anchor, '''    private static func audioCandidate(_ id: String) -> Bool {
        let bundle = id.lowercased()
        let tag = LCUtils.appGroupUserDefault.string(forKey: "BloomBoxMediaTagV1." + bundle)
        if tag == "none" { return false }
        if tag == "music" || tag == "video" { return true }
        return audioGuestIDs.contains(bundle)
    }

''' + catalog_anchor, 'host media audio candidate')
    text = replace_once(text, 'Self.audioGuestIDs.contains(id.lowercased())',
                        'Self.audioCandidate(id)', 'tagged guest preference setter')
    text = replace_once(text, 'Self.audioGuestIDs.contains(app.bundleIdentifier.lowercased())',
                        'Self.audioCandidate(app.bundleIdentifier)', 'tagged guest volume control')

    # The former master key was a *mirror* of whichever per-app slider moved.
    # Keep the name for widget/guest compatibility, migrate exactly once to
    # 100% so existing 2% per-app settings do not get applied twice.
    before = '''    @MainActor private func sync() {
        let palette: [Color] = ['''
    after = '''    @MainActor private func sync() {
        let shared = LCUtils.appGroupUserDefault
        if !shared.bool(forKey: "MediaBloomMasterIndependentV2") {
            shared.set(1.0, forKey: "MediaBloomMasterGainV1")
            shared.set(true, forKey: "MediaBloomMasterIndependentV2")
            shared.synchronize()
        }
        let palette: [Color] = ['''
    text = replace_once(text, before, after, 'master-gain migration')

    # Per-app changes must not overwrite global gain.
    text = replace_once(text,
        '''            shared.set(safeValue, forKey: "MediaBloomAudioGainV1." + id.lowercased())
            shared.set(safeValue, forKey: "MediaBloomMasterGainV1")
''',
        '''            shared.set(safeValue, forKey: "MediaBloomAudioGainV1." + id.lowercased())
''', 'per-guest bridge setter')
    text = replace_once(text,
        '''        shared.set(value, forKey: "MediaBloomMasterGainV1")
        shared.synchronize()
''',
        '''        shared.synchronize()
''', 'classic per-app slider')

    # Original launcher imports UIKit; image picker is iOS 14+, file picker iOS 15+.
    text = replace_once(text, 'import UIKit\n',
                        'import UIKit\nimport PhotosUI\nimport UniformTypeIdentifiers\n',
                        'Photo and file picker imports')
    appearance_source = APPEARANCE.read_text(encoding='utf-8')
    appearance_source = '\n'.join(line for line in appearance_source.splitlines()
                                  if not line.startswith('import '))
    text += '\n\n' + MARK + '\n' + appearance_source + '\n'
    HOST.write_text(text, encoding='utf-8')

    audio = RUNTIME.read_text(encoding='utf-8')
    # Runtime eligibility is now defined once by BloomAudioRuntime.inc.
    # Do not overwrite it with an outdated hard-coded allowlist.
    if 'BloomBoxMediaTagV1.' not in audio or 'MBHasLivePlayer(void)' not in audio:
        raise RuntimeError('Guest media discovery source missing')

    old_gain = '''    NSString *key = [@"MediaBloomAudioGainV1." stringByAppendingString:gMBAudioGuest ?: @""];
    id value = [shared objectForKey:key];
    float slider = [value respondsToSelector:@selector(floatValue)]
        ? MBClampVolume([value floatValue]) : 1.0f;
    // Human hearing does not interpret raw PCM/AVPlayer amplitude linearly.
    // A 50% control used to mean 0.50 signal (-6 dB) and felt too weak.
    // The exponent creates a stronger but smooth 0..100% attenuation curve.
    // 100% is unity, and 0% remains true silence; never amplify > 1.0.
    if (slider < 0.0001f) return 0.0f;
    return powf(slider, 2.6f);'''
    new_gain = '''    // Two INDEPENDENT controls. Both are attenuation only and neither can
    // change the actual hardware volume or boost output above 100%.
    NSString *key = [@"MediaBloomAudioGainV1." stringByAppendingString:gMBAudioGuest ?: @""];
    id individualRaw = [shared objectForKey:key];
    id masterRaw = [shared objectForKey:@"MediaBloomMasterGainV1"];
    float individual = [individualRaw respondsToSelector:@selector(floatValue)]
        ? MBClampVolume([individualRaw floatValue]) : 1.0f;
    float master = [masterRaw respondsToSelector:@selector(floatValue)]
        ? MBClampVolume([masterRaw floatValue]) : 1.0f;
    float combined = individual * master;
    if (combined < 0.0001f) return 0.0f;
    return powf(combined, 2.6f);'''
    audio = replace_once(audio, old_gain, new_gain, 'master times individual attenuation')

    # The overlay now uses the guest-only helper and actual bundle name directly.
    overlay = audio.split('- (void)storeValue:(float)value', 1)[1].split('- (void)sliderMoved:', 1)[0]
    if 'MBSetGuestLevel(value);' not in overlay or 'forKey:@"MediaBloomMasterGainV1"' in overlay:
        raise RuntimeError('Floating volume must remain guest-only')
    RUNTIME.write_text(audio, encoding='utf-8')
    print('PASS: MediaBloom appearance, master x per-guest audio and tag-aware media eligibility installed')


if __name__ == '__main__':
    apply()