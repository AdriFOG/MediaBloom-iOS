# MediaBloom 2.5 — Universal Media Engine (experimental)

- Existing MediaBloom launch eligibility and signing boundaries remain unchanged.
- The runtime attempts AVFoundation volume integration for every admitted guest, not just a list of known bundle IDs. Actual compatibility depends on its playback backend.
- Added AVAudioEngine main-mixer support when the guest accesses that mixer, and scheduled/immediate playback entry points. No new graph nodes, taps or audio recording.
- Music Haptics metadata integration now attempts any eligible actively playing guest with song/artist metadata and Apple Music Haptics enabled. The existing exact-match, rate-limited lookup and official availability checks remain. MusicBrainz/Deezer queries may contain title/artist.
- Default-on for missing settings; existing explicit opt-outs are respected.
- Appearance → BloomAudio → Compatibility and safe mode: global recovery, per-app full safe mode, independent audio and haptics switches. Fully close and reopen a guest after changing its switches. Full safe mode skips MediaBloom guest enhancements, not user-installed third-party tweaks.
- GameBox retains its existing transport/source restrictions. No system volume changes, no Apple Music DRM bypass.
- AudioQueue, AudioUnit/RemoteIO, WebKit out-of-process media, and custom PCM haptic generation are not implemented by this first patch. Device testing is required, including Spotify and VLC. Do not treat target app names as verified compatibility.

This branch is experimental, with no release or main merge.
