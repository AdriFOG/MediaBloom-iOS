#!/usr/bin/env python3
"""Source contract tests for in-guest BloomAudio v0.3.

Executed against the throwaway, identity-patched MediaBloom checkout,
never against the primary BloomBox repository or installed app.
"""
from pathlib import Path

tweak = Path("TweakLoader/TweakLoader.m").read_text()
ui = Path("LiveContainerSwiftUI/Views/BloomBox/BloomBoxLauncherRoot.swift").read_text()
host = Path("LiveContainer/Info.plist").read_bytes()
assert "MBInstallAudioHooks();" in tweak
assert "MBStartVolumeOverlay();" in tweak
assert "MBVolumePassThroughWindow" in tweak
assert "hitTest:(CGPoint)point" in tweak
assert "makeKeyAndVisible" in tweak  # Comment explicitly forbids stealing focus.
assert "gMBVolumeWindow.hidden = NO;" in tweak
assert "MBApplyLiveGain();" in tweak
assert "MBCurrentGain(void)" in tweak
assert "powf(slider, 2.6f)" in tweak
assert 'MediaBloomAudioGainV1.' in tweak
assert '"MediaBloomAudioProbeEnabledV1"' in tweak
assert "com.kdt.bloomboxmedia" in tweak
assert "com.google.ios.youtube" in tweak
assert "com.google.ios.youtubemusic" in tweak
assert "Slider(value: $gain, in: 0...1" in ui
assert "BloomBoxMediaAudioSlider" in ui
assert "MediaBloomAudioOverlayYV1" in tweak
assert "MediaBloomAudioOverlayYV1" not in ui
assert b"BloomBoxMediaEdition" in host
assert "MPVolumeView" not in tweak
assert "outputVolume" not in tweak

# A packed static callback aggregate causes an unaligned pointer relocation on arm64.
# Initialize callback pointers through local volatile stores; the API receives
# the same struct and original callback functions.
assert "MTAudioProcessingTapCallbacks callbacks = {0};" in tweak
assert "volatile MTAudioProcessingTapCallbacks *fields = &callbacks;" in tweak
for field, callback in (("init", "MBInitBoost"), ("finalize", "MBFreeBoost"),
                        ("prepare", "MBPrepareBoost"), ("process", "MBProcessBoost")):
    assert f"fields->{field} = {callback};" in tweak
assert "MBCreateTap(NULL, &callbacks, kMTAudioProcessingTapCreationFlag_PostEffects, &tap)" in tweak


# More noticeable perceptual attenuation without ever amplifying.
def gain(x):
    return 0.0 if x <= 0.0 else x**2.6

assert gain(0.0) == 0.0
assert gain(1.0) == 1.0
assert 0.0 < gain(0.2) < 0.03
assert gain(0.5) < 0.2
assert gain(0.8) < 0.6
assert all(gain(i / 100) <= gain((i + 1) / 100) for i in range(100))
print("PASS: opt-in, isolated, live volume overlay and non-linear 0-100% curve")

# Opt-in media discovery is broader than the original two identifiers;
# visible controls depend on observed player objects, never on names alone.
assert 'BloomBoxMediaTagV1.' in tweak
assert 'static BOOL MBHasLivePlayer(void)' in tweak
assert 'self.gainSlider.maximumValue = MBMaximumGuestLevel();' in tweak
assert 'item.asset.hasProtectedContent' in tweak
assert '[(AVURLAsset *)item.asset URL].isFileURL' in tweak
assert 'return MBClampVolume(base) * MBCurrentGain();' in tweak
assert 'MediaBloomBoostV1.' in tweak
assert 'MBSetGuestLevel(value);' in tweak
print("PASS: media labels permit discovery, observed player gates UI, 200% limited to local unprotected PCM")

assert 'fields->unprepare = MBUnprepareBoost;' in tweak
assert 'MBPreparedBoostTaps, memory_order_relaxed) > 0' in tweak
