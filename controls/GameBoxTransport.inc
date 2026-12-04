@import AVFoundation;
@import MediaPlayer;

// Snapshot one of the public player types already tracked by BloomAudio. These
// strong references live only during the current guest heartbeat.
@interface MBGameBoxPlayerSample : NSObject
@property(nonatomic, strong) id player;
@property(nonatomic, strong) id item;
@property(nonatomic) double time;
@property(nonatomic) double length;
@property(nonatomic) double rate;
@property(nonatomic) BOOL playing;
@property(nonatomic) BOOL paused;
@property(nonatomic) BOOL ready;
@property(nonatomic, copy) NSDictionary *metadata;
@end
@implementation MBGameBoxPlayerSample
@end

static MBGameBoxPlayerSample *MBGameBoxObserve(id object) {
    MBGameBoxPlayerSample *s = [MBGameBoxPlayerSample new];
    s.player = object;
    if ([object isKindOfClass:AVPlayer.class]) {
        AVPlayer *p = object;
        AVPlayerItem *item = p.currentItem;
        s.item = item;
        if (!item || item.status != AVPlayerItemStatusReadyToPlay) return s;
        s.time = CMTimeGetSeconds(p.currentTime);
        s.length = CMTimeGetSeconds(item.duration);
        s.playing = p.timeControlStatus == AVPlayerTimeControlStatusPlaying;
        s.paused = p.timeControlStatus == AVPlayerTimeControlStatusPaused;
        s.rate = s.paused ? 0 : p.rate;
#if TARGET_OS_IOS
        if (@available(iOS 16.0, *)) s.metadata = item.nowPlayingInfo;
#endif
    } else if ([object isKindOfClass:AVAudioPlayer.class]) {
        AVAudioPlayer *p = object;
        s.item = p;  // An AVAudioPlayer represents a single sound.
        s.time = p.currentTime;
        s.length = p.duration;
        s.playing = p.isPlaying;
        s.rate = s.playing ? (p.enableRate ? p.rate : 1) : 0;
        // isPlaying == NO also describes a stopped player. The adapter only
        // recognizes a pause it requested at a known playhead.
    } else { return nil; }
    s.ready = isfinite(s.time) && s.time >= 0 && isfinite(s.rate) && s.rate >= 0 && s.rate <= 4;
    return s;
}

typedef NS_ENUM(NSInteger, MBItemIdentity) { MBUnlabelledItem, MBMatchingItem, MBConflictingItem };

static MBItemIdentity MBIdentifyItem(NSDictionary *metadata, NSArray *song) {
    NSString *title = metadata[MPMediaItemPropertyTitle];
    NSString *artist = metadata[MPMediaItemPropertyArtist];
    if (![title isKindOfClass:NSString.class]) title = nil;
    if (![artist isKindOfClass:NSString.class]) artist = nil;
    if ((title.length && ![title isEqual:song[0]]) ||
        (artist.length && [song[1] length] && ![artist isEqual:song[1]])) return MBConflictingItem;
    return title.length && artist.length && [artist isEqual:song[1]] ? MBMatchingItem : MBUnlabelledItem;
}

@interface MBGameBoxTransport : NSObject
@property(nonatomic, weak) id player;
@property(nonatomic, weak) id item;
@property(nonatomic, copy) NSArray *song;
@property(nonatomic, copy) NSString *ticket;
@property(nonatomic, copy) NSDictionary *pending;
@property(nonatomic, copy) NSString *ackID;
@property(nonatomic, copy) NSString *ackStatus;
@property(nonatomic, copy) NSString *pauseDiagnostic;
@property(nonatomic, strong) NSNumber *audioPausePosition;
@end

@implementation MBGameBoxTransport
- (BOOL)same:(MBGameBoxPlayerSample *)s song:(NSArray *)song {
    return s && self.player == s.player && self.item == s.item && [self.song isEqual:song];
}

- (BOOL)ownedAudioPause:(MBGameBoxPlayerSample *)s {
    return self.audioPausePosition && !s.playing && s.time > 0 &&
           fabs(self.audioPausePosition.doubleValue - s.time) <= 0.5;
}

- (MBGameBoxPlayerSample *)playerForSong:(NSArray *)song duration:(double)duration position:(double)position rate:(double)rate {
    self.pauseDiagnostic = @"audio_disabled";
    if (![NSUserDefaults.lcSharedDefaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]) return nil;
    NSUInteger players = 0, ready = 0;
    BOOL renderer = NO, conflict = NO;
    MBGameBoxPlayerSample *candidate = nil;
    for (id object in gMBAudioObjects.allObjects) {
        MBGameBoxPlayerSample *s = MBGameBoxObserve(object);
        if (!s) {
            if ([object isKindOfClass:AVSampleBufferAudioRenderer.class]) renderer = YES;
            continue;
        }
        ++players;
        if (!s.ready) continue;
        ++ready;
        BOOL bound = [self same:s song:song];
        BOOL audio = [object isKindOfClass:AVAudioPlayer.class];
        if (audio) {
            s.paused = bound && [self ownedAudioPause:s];
            if (!s.playing && !s.paused) continue;
        }
        MBItemIdentity identity = MBIdentifyItem(s.metadata, song);
        if (identity == MBConflictingItem) { conflict = YES; continue; }
        BOOL namedItem = identity == MBMatchingItem;
        BOOL knownLengths = isfinite(duration) && duration > 0 && isfinite(s.length) && s.length > 0;
        if (knownLengths && fabs(s.length - duration) > 1.5) continue;
        if (isfinite(s.length) && s.length > 0 && s.time >= s.length - 0.3) continue;
        if (!bound) {
            // A complete item-level title/artist can identify the song even if
            // the guest published its playhead before our first observation.
            BOOL timeline = knownLengths && isfinite(position) && fabs(s.time - position) <= 3;
            if (!namedItem && !timeline) continue;
            if (isfinite(rate) ? fabs(s.rate - rate) > 0.05 : !namedItem) continue;
        }
        if (candidate) { self.pauseDiagnostic = @"ambiguous"; return nil; }
        candidate = s;
    }
    if (candidate) self.pauseDiagnostic = nil;
    else if (!players) self.pauseDiagnostic = renderer ? @"renderer_only" : @"no_avplayer";
    else if (!ready) self.pauseDiagnostic = @"player_not_ready";
    else self.pauseDiagnostic = conflict ? @"metadata_mismatch" : @"timeline_mismatch";
    return candidate;
}

- (void)sample:(NSMutableDictionary *)data commandURL:(NSURL *)url {
    NSDate *now = data[@"updatedAt"];
    NSArray *song = @[data[@"title"], data[@"artist"]];
    NSNumber *elapsed = data[@"position"], *rate = data[@"rate"];
    double position = elapsed ? elapsed.doubleValue : NAN;
    if (rate.doubleValue > 0) position += [now timeIntervalSinceDate:data[@"positionAt"]] * rate.doubleValue;
    MBGameBoxPlayerSample *s = [self playerForSong:song duration:[data[@"duration"] doubleValue]
        position:position rate:rate ? rate.doubleValue : NAN];
    BOOL same = [self same:s song:song];
    if (!same) {
        self.ticket = s ? NSUUID.UUID.UUIDString : nil;
        self.player = s.player;
        self.item = s.item;
        self.song = song;
        self.audioPausePosition = nil;
    }
    BOOL awaiting = self.pending != nil;
    NSDictionary *request = self.pending;
    if (!awaiting && self.ticket) {
        NSNumber *size = nil;
        if ([url getResourceValue:&size forKey:NSURLFileSizeKey error:nil] && size.unsignedIntegerValue <= 2048) {
            NSData *bytes = [NSData dataWithContentsOfURL:url];
            id plist = bytes.length && bytes.length <= 2048 ? [NSPropertyListSerialization
                propertyListWithData:bytes options:0 format:nil error:nil] : nil;
            if ([plist isKindOfClass:NSDictionary.class]) request = plist;
        }
    }
    NSString *action = request[@"action"];
    BOOL wantPause = [action isEqual:@"pause"];
    if ([request[@"id"] isKindOfClass:NSString.class] && [[NSUUID alloc] initWithUUIDString:request[@"id"]] &&
        [request[@"issuedAt"] isKindOfClass:NSDate.class] && (wantPause || [action isEqual:@"play"])) {
        BOOL matches = awaiting || [self.ticket isEqual:request[@"ticket"]];
        MBTransportDecision decision = MBDecideTransport(matches, [now timeIntervalSinceDate:request[@"issuedAt"]],
            same && (awaiting || s.playing || s.paused), awaiting, wantPause ? s.paused : s.playing);
        if (decision != MBIgnore) {
            if (!awaiting) self.ticket = s ? NSUUID.UUID.UUIDString : nil;
            self.ackID = request[@"id"];
            if (decision == MBApply) {
                BOOL accepted = YES;
                if ([s.player isKindOfClass:AVAudioPlayer.class]) {
                    AVAudioPlayer *audio = s.player;
                    if (wantPause) {
                        self.audioPausePosition = @(s.time);
                        [audio pause];
                    } else { accepted = [audio play]; }
                } else {
                    AVPlayer *av = s.player;
                    if (wantPause) [av pause]; else [av play];
                }
                // Observe again before returning to iOS. A pause may suspend
                // the guest before its next scheduled heartbeat.
                MBGameBoxPlayerSample *observed = MBGameBoxObserve(s.player);
                if ([observed.player isKindOfClass:AVAudioPlayer.class]) observed.paused = [self ownedAudioPause:observed];
                BOOL stillBound = [self same:observed song:song] && observed.ready;
                decision = accepted ? MBDecideTransport(YES, [NSDate.date timeIntervalSinceDate:request[@"issuedAt"]],
                    stillBound, YES, wantPause ? observed.paused : observed.playing) : MBUnsupported;
                s = stillBound ? observed : nil;
                if (!stillBound) self.ticket = nil;
            }
            self.pending = decision == MBWait ? request : nil;
            if (decision == MBConfirmed && !wantPause) self.audioPausePosition = nil;
            self.ackStatus = decision == MBConfirmed ? @"confirmed" : decision == MBExpired ? @"expired" :
                decision == MBWait ? @"pending" : @"unsupported";
        }
    }
    if (self.pauseDiagnostic) data[@"pauseDiagnostic"] = self.pauseDiagnostic;
    else if (!s.playing && !s.paused) data[@"pauseDiagnostic"] = @"player_waiting";
    if (s.playing || s.paused) {
        data[@"position"] = @(s.time);
        data[@"positionAt"] = now;
        data[@"rate"] = @(s.rate);
        if (!self.pending && self.ticket) data[@"ticket"] = self.ticket;
    }
    if (self.ackID && self.ackStatus) {
        data[@"ackID"] = self.ackID;
        data[@"ackStatus"] = self.ackStatus;
    }
}
@end
