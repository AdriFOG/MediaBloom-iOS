# GameBox bridge V1 — device gate

Read-only snapshot from the guest's existing MPNowPlayingInfoCenter, independent of Music Haptics. No changes to entitlements or guest launch. The marker and binary plist live at the existing signed App Group root, never in a private fallback container. Sample every 2 seconds only while the guest process runs normally. A six-second heartbeat expiry on GameBox marks the last song; rate/position can be absent. Artwork is bounded to 160 px and 64 KiB. No player control, network, credentials or forced background execution.

Test with both branch builds signed by the same SideStore identity: open GameBox > Música > Activar puente, then open shared YouTube Music in MediaBloom and play. Return to GameBox without restarting the guest, check title/artist and reported position; change track and pause via iOS lock screen, reopen panel, then force-close MediaBloom and wait >6 s. If no snapshot arrives, check the actual signed App Group and that the guest TweakLoader runs; do not proceed to commands until verified. Spotify and Apple Music are allowlisted for the same read-only probe, not confirmed. Disable the bridge to remove the marker and snapshot. No playlist/API key or controls at this gate.

## Compact card / command checkpoint

GameBox can send play or pause when the YouTube Music guest advertises a one-use ticket. Enable BloomAudio in MediaBloom before starting the guest. The same signed App Group and the existing opt-in tracker's unique, ready AVPlayer/item must match Now Playing time and duration. No match, ambiguous players, a suspended guest, and other services do not gain controls. The guest consumes the ticket before calling AVPlayer, then samples timeControlStatus on its ordinary heartbeat. A new item invalidates its ticket, and an eight-second deadline bounds every command. Queue skips have no supported queue owner here.

Device gate: play in YouTube Music, open the GameBox card, pause, wait for confirmation and listen, then resume. Repeat after background suspension and with BloomAudio disabled. CI exercises the decision function and builds the IPA. Audibility and the specific playback backend of an installed YouTube Music version require the signed iPhone pair.

## YouTube Music volume

Volume uses a separate eight-second, one-use local request. When BloomAudio is enabled and has a supported tracked player, the guest accepts a bounded per-app level and confirms after invoking the in-process setters. This never writes the system or master volume and does not require a Pause ticket. No extra timer or wake-up is added. An acknowledgement reports setter application, not measured audibility.

On iPhone, keep the same YouTube Music track playing, return to GameBox, lower the volume and listen without changing tracks or opening MediaBloom. Check that game audio stays unchanged, that pausing support is independent, and that disabled or suspended guests do not confirm a change.

## Optional YouTube Music transport adapter

BloomAudio already observes AVPlayer, AVAudioPlayer and audio renderers inside the opted-in guest. A working gain slider proves an in-process volume path. It does not identify the song player. On the existing heartbeat this adapter checks the exact current item, published duration, playhead and rate. On iOS 16+ an exact item-level title and artist can establish identity when the initial Now Playing timestamp is stale. Conflicting metadata or equally matching players suppress control. The receiver re-reads state immediately after a call and uses its next ordinary heartbeat if the player is still transitioning. The ticket remains single-use.

For AVAudioPlayer the first match must be playing. Resume is offered only for a sound paused by this adapter and still at that playhead. A failed play call receives an unsupported receipt. A sample-buffer audio renderer alone exposes gain, with no verified song player or service queue.

Apple documents a queue of media items for AVQueuePlayer. Those items can represent segments; there is no service playlist/history contract here. MPRemoteCommandCenter registers handlers for incoming system events. Google's IFrame API controls its own embedded player. None provides a supported previous/next operation on this shared native YouTube Music song queue. Both skip indicators stay disabled. [AVQueuePlayer](https://developer.apple.com/documentation/avfoundation/avqueueplayer) · [MPRemoteCommandCenter](https://developer.apple.com/documentation/mediaplayer/mpremotecommandcenter) · [YouTube IFrame API](https://developers.google.com/youtube/iframe_api_reference)

CI sends actual binary mailbox commands to a local AVPlayer playing a synthetic video clock. Pause and resume each require the matching receipt, native timeControlStatus and stationary/advancing playhead. An audio-player fixture exercises ambiguous sources, refused play, duplicates and a stopped sound. On iPhone, check the actual diagnostic, both commands separately, audible output, and the already-tested gain slider. A suspended guest can time out.
