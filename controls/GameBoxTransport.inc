@import AVFoundation;

// Only objects already tracked by the user's BloomAudio opt-in are eligible.
// Bind a single ready item to the guest's own published duration, playhead and rate.
@interface MBGameBoxTransport : NSObject
@property(nonatomic, weak) AVPlayer *player;
@property(nonatomic, weak) AVPlayerItem *item;
@property(nonatomic, copy) NSArray *song;
@property(nonatomic, copy) NSString *ticket;
@property(nonatomic, copy) NSDictionary *pending;
@property(nonatomic, copy) NSString *ackID;
@property(nonatomic, copy) NSString *ackStatus;
@property(nonatomic, copy) NSString *pauseDiagnostic;
@end

@implementation MBGameBoxTransport
- (AVPlayer *)playerForSong:(NSArray *)song duration:(double)duration position:(double)position rate:(double)rate {
    self.pauseDiagnostic = @"audio_disabled";
    if (![NSUserDefaults.lcSharedDefaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]) return nil;
    NSUInteger playerCount = 0;
    NSUInteger readyCount = 0;
    AVPlayer *candidate = nil;
    for (id object in gMBAudioObjects.allObjects) {
        if (![object isKindOfClass:AVPlayer.class]) continue;
        ++playerCount;
        AVPlayer *player = object;
        AVPlayerItem *item = player.currentItem;
        if (!item || item.status != AVPlayerItemStatusReadyToPlay) continue;
        ++readyCount;
        double length = CMTimeGetSeconds(item.duration);
        double time = CMTimeGetSeconds(player.currentTime);
        if (!isfinite(length) || !isfinite(time) || !isfinite(duration) || duration <= 0 ||
            fabs(length - duration) > 1.5 || time >= length - 0.3) continue;
        BOOL bound = self.player == player && self.item == item && [self.song isEqual:song];
        if (!bound && (!isfinite(position) || fabs(time - position) > 3 ||
            !isfinite(rate) || fabs(player.rate - rate) > 0.05)) continue;
        if (candidate) {
            self.pauseDiagnostic = @"ambiguous";
            return nil;
        }
        candidate = player;
    }
    self.pauseDiagnostic = candidate ? nil : (playerCount == 0 ? @"no_avplayer" :
        (readyCount == 0 ? @"player_not_ready" : @"timeline_mismatch"));
    return candidate;
}

- (void)sample:(NSMutableDictionary *)data commandURL:(NSURL *)url {
    NSDate *now = data[@"updatedAt"];
    NSArray *song = @[data[@"title"], data[@"artist"]];
    NSNumber *elapsed = data[@"position"];
    NSNumber *rate = data[@"rate"];
    // V1 position is anchored when the guest last changed Now Playing info.
    double position = elapsed ? elapsed.doubleValue : NAN;
    if (rate.doubleValue > 0) position += [now timeIntervalSinceDate:data[@"positionAt"]] * rate.doubleValue;
    AVPlayer *player = [self playerForSong:song duration:[data[@"duration"] doubleValue]
        position:position rate:rate ? rate.doubleValue : NAN];
    BOOL same = player && self.player == player && self.item == player.currentItem && [self.song isEqual:song];
    if (!same) {
        self.ticket = player ? NSUUID.UUID.UUIDString : nil;
        self.player = player;
        self.item = player.currentItem;
        self.song = song;
    }
    BOOL playing = player && player.timeControlStatus == AVPlayerTimeControlStatusPlaying;
    BOOL paused = player && player.timeControlStatus == AVPlayerTimeControlStatusPaused;
    if (self.pauseDiagnostic) {
        data[@"pauseDiagnostic"] = self.pauseDiagnostic;
    } else if (!playing && !paused) {
        data[@"pauseDiagnostic"] = @"player_waiting";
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
            same && (awaiting || playing || paused), awaiting, wantPause ? paused : playing);
        if (decision != MBIgnore) {
            // Consume before touching playback; a retry or relaunch cannot reuse this UUID.
            if (!awaiting) self.ticket = player ? NSUUID.UUID.UUIDString : nil;
            self.ackID = request[@"id"];
            if (decision == MBApply) {
                self.pending = request;
                self.ackStatus = @"pending";
                if (wantPause) [player pause]; else [player play];
            } else if (decision != MBWait) {
                self.pending = nil;
                self.ackStatus = decision == MBConfirmed ? @"confirmed" : decision == MBExpired ? @"expired" : @"unsupported";
            }
        }
    }
    if (player && (playing || paused)) {
        double time = CMTimeGetSeconds(player.currentTime);
        if (isfinite(time) && time >= 0) {
            data[@"position"] = @(time);
            data[@"positionAt"] = now;
            data[@"rate"] = paused ? @0 : @(player.rate);
        }
        if (!self.pending && self.ticket) data[@"ticket"] = self.ticket;
    }
    if (self.ackID && self.ackStatus) {
        data[@"ackID"] = self.ackID;
        data[@"ackStatus"] = self.ackStatus;
    }
}
@end
