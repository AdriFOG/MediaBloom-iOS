// Opt-in, read-only YouTube Music guest telemetry for MediaBloom only.
// Injected into the existing TweakLoader after BloomAudio. No player mutation,
// audio recording, network requests, private Google method hooks or ISRC spoofing.
#import <Foundation/Foundation.h>
#import <objc/message.h>
#include <dlfcn.h>
#include <math.h>

static NSString * const kMBGuestProbeEnabled = @"MediaBloomHapticsGuestCaptureV1";
static NSString * const kMBGuestProbeSamples = @"MediaBloomHapticsGuestSamplesV1";
static NSString * const kMBGuestProbeUpdated = @"MediaBloomHapticsGuestUpdatedV1";
static NSString * const kMBGuestProbeEvents = @"MediaBloomHapticsGuestEventsV1";
static NSString *gMBGuestSongSignature = nil;
static NSInteger gMBGuestSampleCount = 0;
static BOOL gMBGuestProbeReportedEmpty = NO;

// An opt-in official haptics bridge is linked after this read-only probe.
static void MBMHInspectCurrentSong(NSDictionary *info, NSString *title,
                                 NSString *artist, NSString *existingISRC);
static void MBMHStartGuestObserver(void);
static void MBMHFastRefreshNowPlaying(void);
static void MBMHForceResync(void);
static void MBMHUpdateGuestOverlay(void);

static NSString *MBGuestStringSymbol(const char *symbolName) {
    NSString * const *address = (NSString * const *)dlsym(RTLD_DEFAULT, symbolName);
    return address ? *address : nil;
}

static NSString *MBGuestString(NSDictionary *info, NSString *key) {
    id value = key.length > 0 ? info[key] : nil;
    return [value isKindOfClass:NSString.class]
        ? [value stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet]
        : @"";
}

static void MBGuestAppendHapticEvent(NSString *event) {
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    NSArray *oldEvents = [shared arrayForKey:kMBGuestProbeEvents] ?: @[];
    NSMutableArray *events = [NSMutableArray arrayWithArray:oldEvents];
    NSString *time = [NSDateFormatter localizedStringFromDate:NSDate.date
                                                    dateStyle:NSDateFormatterNoStyle
                                                    timeStyle:NSDateFormatterMediumStyle];
    [events addObject:[NSString stringWithFormat:@"%@ · %@", time, event]];
    if (events.count > 24) {
        [events removeObjectsInRange:NSMakeRange(0, events.count - 24)];
    }
    [shared setObject:events forKey:kMBGuestProbeEvents];
    [shared synchronize];
}

static void MBGuestInspectNowPlaying(void) {
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    [shared synchronize];
    if (![shared boolForKey:kMBGuestProbeEnabled]) return;

    gMBGuestSampleCount++;
    Class centerClass = NSClassFromString(@"MPNowPlayingInfoCenter");
    NSDictionary *info = nil;
    SEL defaultCenterSel = NSSelectorFromString(@"defaultCenter");
    SEL nowPlayingSel = NSSelectorFromString(@"nowPlayingInfo");
    if (centerClass && [centerClass respondsToSelector:defaultCenterSel]) {
        id center = ((id (*)(id, SEL))objc_msgSend)(centerClass, defaultCenterSel);
        if (center && [center respondsToSelector:nowPlayingSel]) {
            id candidate = ((id (*)(id, SEL))objc_msgSend)(center, nowPlayingSel);
            if ([candidate isKindOfClass:NSDictionary.class]) info = candidate;
        }
    }
    NSString *title = MBGuestString(info, MBGuestStringSymbol("MPMediaItemPropertyTitle"));
    NSString *artist = MBGuestString(info, MBGuestStringSymbol("MPMediaItemPropertyArtist"));
    NSString *isrc = @"";
    if (@available(iOS 18.0, *)) {
        isrc = MBGuestString(info,
            MBGuestStringSymbol("MPNowPlayingInfoPropertyInternationalStandardRecordingCode"));
    }
    if (!gMBGuestProbeReportedEmpty && info.count == 0) {
        gMBGuestProbeReportedEmpty = YES;
        MBGuestAppendHapticEvent(@"Guest: Now Playing dictionary is empty/unavailable");
    }

    NSString *signature = [NSString stringWithFormat:@"%@|%@|%@", title, artist, isrc];
    if (title.length > 0 || isrc.length > 0) {
        if (![signature isEqualToString:gMBGuestSongSignature]) {
            gMBGuestSongSignature = [signature copy];
            NSString *description = title.length ? title : @"(unknown title)";
            if (artist.length) description = [description stringByAppendingFormat:@" — %@", artist];
            MBGuestAppendHapticEvent([NSString stringWithFormat:
                @"Guest song: %@ | ISRC: %@", description,
                isrc.length ? isrc : @"not provided"]);
        }
    }
    // The official experiment only runs when explicitly opted in.
    MBMHInspectCurrentSong(info, title, artist, isrc);

    // Heartbeat proves guest code executed; absence of metadata does not mean
    // the player stopped or that a song has no haptic track.
    [shared setInteger:gMBGuestSampleCount forKey:kMBGuestProbeSamples];
    [shared setObject:NSDate.date forKey:kMBGuestProbeUpdated];
    [shared synchronize];
}

// GameBox bridge V1: independent of the opt-in Music Haptics probe.
// Local opt-in bridge; no background task, audio session, account data or network.
static NSURL *MBGameBoxBridgeRoot(void) {
    Class cls = NSClassFromString(@"LCSharedUtils");
    SEL sel = NSSelectorFromString(@"appGroupPath");
    if (![cls respondsToSelector:sel]) return nil;
    NSURL *group = ((id (*)(id, SEL))objc_msgSend)(cls, sel);
    return [group isFileURL] ? group : nil;
}

static NSNumber *MBGameBoxNumber(NSDictionary *info, const char *symbol) {
    NSString *key = MBGuestStringSymbol(symbol);
    id value = key ? info[key] : nil;
    return [value isKindOfClass:NSNumber.class] && isfinite([value doubleValue]) ? value : nil;
}

// Independent from transport: BloomAudio can adjust several player types.
static NSArray *MBGameBoxVolumePlayers(void) {
    if (![gMBAudioGuest isEqualToString:@"com.google.ios.youtubemusic"] ||
        ![NSUserDefaults.lcSharedDefaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]) return @[];
    Class av = NSClassFromString(@"AVPlayer");
    Class file = NSClassFromString(@"AVAudioPlayer");
    Class renderer = NSClassFromString(@"AVSampleBufferAudioRenderer");
    NSMutableArray *players = [NSMutableArray new];
    for (id player in gMBAudioObjects.allObjects) {
        if ((gMBAudioAVPlayerSetVolume && [player isKindOfClass:av]) ||
            (gMBAudioAVAudioPlayerSetVolume && [player isKindOfClass:file]) ||
            (gMBAudioAVRendererSetVolume && [player isKindOfClass:renderer])) [players addObject:player];
    }
    return players;
}

static NSDictionary *MBGameBoxReadVolumeRequest(NSURL *url) {
    NSNumber *size = nil;
    if (![url getResourceValue:&size forKey:NSURLFileSizeKey error:nil] ||
        size.unsignedIntegerValue == 0 || size.unsignedIntegerValue > 2048) return nil;
    NSData *bytes = [NSData dataWithContentsOfURL:url];
    if (!bytes.length || bytes.length > 2048) return nil;
    id plist = [NSPropertyListSerialization propertyListWithData:bytes options:0 format:nil error:nil];
    return [plist isKindOfClass:NSDictionary.class] ? plist : nil;
}

static void MBInstallGameBoxBridge(void) {
    if (!MBIsMediaHost()) return;
    NSString *source = NSUserDefaults.lcGuestAppId.lowercaseString;
    if (![@[@"com.google.ios.youtubemusic", @"com.spotify.client", @"com.apple.music"] containsObject:source ?: @""]) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        dlopen("/System/Library/Frameworks/MediaPlayer.framework/MediaPlayer", RTLD_LAZY);
        NSURL *root = MBGameBoxBridgeRoot();
        if (!root) return;
        NSURL *enabled = [root URLByAppendingPathComponent:@"MediaBloomGameBoxV1.enabled"];
        NSURL *snapshot = [root URLByAppendingPathComponent:@"MediaBloomGameBoxV1.plist"];
        NSURL *command = [root URLByAppendingPathComponent:@"MediaBloomGameBoxV2.command"];
        NSURL *volumeURL = [root URLByAppendingPathComponent:@"MediaBloomGameBoxV1.volume"];
        __block NSString *volumeTicket = nil;
        __block NSString *volumeAckID = nil;
        __block MBGameBoxTransport *transport = nil;
        __block NSDictionary *lastIdentity = nil;
        __block NSDate *positionAt = nil;
        __block NSData *cover = nil;
        void (^sample)(void) = ^{
            if (![NSFileManager.defaultManager fileExistsAtPath:enabled.path]) {
                lastIdentity = nil; positionAt = nil; cover = nil; transport = nil;
                volumeTicket = nil; volumeAckID = nil;
                return;
            }
            Class cls = NSClassFromString(@"MPNowPlayingInfoCenter");
            SEL centerSel = NSSelectorFromString(@"defaultCenter");
            SEL infoSel = NSSelectorFromString(@"nowPlayingInfo");
            if (![cls respondsToSelector:centerSel]) return;
            id center = ((id (*)(id, SEL))objc_msgSend)(cls, centerSel);
            if (![center respondsToSelector:infoSel]) return;
            NSDictionary *info = ((id (*)(id, SEL))objc_msgSend)(center, infoSel);
            if (![info isKindOfClass:NSDictionary.class]) return;
            NSString *title = MBGuestString(info, MBGuestStringSymbol("MPMediaItemPropertyTitle"));
            NSString *artist = MBGuestString(info, MBGuestStringSymbol("MPMediaItemPropertyArtist"));
            if (!title.length) return; // Preserve last song, do not refresh its timestamp.
            NSNumber *duration = MBGameBoxNumber(info, "MPMediaItemPropertyPlaybackDuration");
            NSNumber *position = MBGameBoxNumber(info, "MPNowPlayingInfoPropertyElapsedPlaybackTime");
            NSNumber *rate = MBGameBoxNumber(info, "MPNowPlayingInfoPropertyPlaybackRate");
            if (duration.doubleValue <= 0) duration = nil;
            if (position.doubleValue < 0) position = nil;
            if (rate.doubleValue < 0 || rate.doubleValue > 4) rate = nil;
            NSDate *now = NSDate.date;
            NSDictionary *identity = @{@"title":title, @"artist":artist, @"duration":duration ?: NSNull.null,
                @"position":position ?: NSNull.null, @"rate":rate ?: NSNull.null};
            BOOL changedSong = ![lastIdentity[@"title"] isEqual:title] || ![lastIdentity[@"artist"] isEqual:artist];
            if (![lastIdentity isEqual:identity] || !positionAt) positionAt = now;
            if (changedSong) cover = nil;
            if (!cover) {
                NSString *key = MBGuestStringSymbol("MPMediaItemPropertyArtwork");
                id artwork = key ? info[key] : nil;
                SEL imageSel = NSSelectorFromString(@"imageWithSize:");
                if ([artwork respondsToSelector:imageSel]) {
                    UIImage *image = ((id (*)(id, SEL, CGSize))objc_msgSend)(artwork, imageSel, CGSizeMake(160,160));
                    if ([image isKindOfClass:UIImage.class]) {
                        UIGraphicsImageRendererFormat *format = [UIGraphicsImageRendererFormat defaultFormat];
                        format.scale = 1;
                        UIGraphicsImageRenderer *renderer = [[UIGraphicsImageRenderer alloc] initWithSize:CGSizeMake(160,160) format:format];
                        UIImage *small = [renderer imageWithActions:^(UIGraphicsImageRendererContext *ctx) {
                            [image drawInRect:CGRectMake(0,0,160,160)];
                        }];
                        NSData *jpeg = UIImageJPEGRepresentation(small, 0.65);
                        if (jpeg.length && jpeg.length <= 65536) cover = jpeg;
                    }
                }
            }
            lastIdentity = identity;
            NSMutableDictionary *data = [@{@"version":@1, @"source":source, @"title":title,
                @"artist":artist, @"updatedAt":now, @"positionAt":positionAt} mutableCopy];
            if (duration) data[@"duration"] = duration;
            if (position) data[@"position"] = position;
            if (rate) data[@"rate"] = rate;
            if ([source isEqualToString:@"com.google.ios.youtubemusic"]) {
                if (!transport) transport = [MBGameBoxTransport new];
                [transport sample:data commandURL:command];
                NSArray *players = MBGameBoxVolumePlayers();
                if (players.count) {
                    if (!volumeTicket) volumeTicket = NSUUID.UUID.UUIDString;
                    NSDictionary *request = MBGameBoxReadVolumeRequest(volumeURL);
                    NSDate *issued = request[@"issuedAt"];
                    NSString *identifier = request[@"id"];
                    NSNumber *asked = request[@"level"];
                    double age = [issued isKindOfClass:NSDate.class] ? [now timeIntervalSinceDate:issued] : -1;
                    double level = [asked isKindOfClass:NSNumber.class] ? asked.doubleValue : NAN;
                    if ([volumeTicket isEqual:request[@"ticket"]] && age >= 0 && age < 8 &&
                        isfinite(level) && level >= 0 && level <= 1 &&
                        [identifier isKindOfClass:NSString.class] && [[NSUUID alloc] initWithUUIDString:identifier]) {
                        volumeTicket = NSUUID.UUID.UUIDString;
                        [NSUserDefaults.lcSharedDefaults setFloat:(float)level
                            forKey:[@"MediaBloomAudioGainV1." stringByAppendingString:source]];
                        [NSUserDefaults.lcSharedDefaults synchronize];
                        MBApplyLiveGain();
                        volumeAckID = identifier;
                    }
                    id saved = [NSUserDefaults.lcSharedDefaults objectForKey:
                        [@"MediaBloomAudioGainV1." stringByAppendingString:source]];
                    data[@"volumeLevel"] = @([saved isKindOfClass:NSNumber.class] ? MBClampVolume([saved floatValue]) : 1.0f);
                    data[@"volumeTicket"] = volumeTicket;
                    if (volumeAckID) data[@"volumeAckID"] = volumeAckID;
                } else {
                    volumeTicket = nil;
                    volumeAckID = nil;
                }
            }
            if (cover) data[@"artwork"] = cover;
            if ([NSFileManager.defaultManager fileExistsAtPath:enabled.path]) {
                NSData *payload = [NSPropertyListSerialization dataWithPropertyList:data
                    format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
                [payload writeToURL:snapshot options:NSDataWritingAtomic error:nil];
            }
        };
        sample();
        [NSTimer scheduledTimerWithTimeInterval:2 repeats:YES block:^(NSTimer *timer) { sample(); }];
    });
}

static void MBInstallGuestHapticsProbe(void) {
    MBInstallGameBoxBridge();
    if (!MBIsMediaHost()) return; // Never activate in original BloomBox.
    NSString *guest = NSUserDefaults.lcGuestAppId.lowercaseString;
    if (![guest isEqualToString:@"com.google.ios.youtubemusic"]) return;

    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    [shared synchronize];
    if (![shared boolForKey:kMBGuestProbeEnabled]) return;

    dispatch_async(dispatch_get_main_queue(), ^{
        dlopen("/System/Library/Frameworks/MediaPlayer.framework/MediaPlayer", RTLD_LAZY);
        gMBGuestSampleCount = 0;
        gMBGuestProbeReportedEmpty = NO;
        gMBGuestSongSignature = nil;
        MBGuestAppendHapticEvent(@"Guest probe loaded in YouTube Music");
        MBMHStartGuestObserver();
        MBGuestInspectNowPlaying();
        MBMHUpdateGuestOverlay();
        // Music Haptics should not wait for the 2-second diagnostics heartbeat.
        // Fast tick only reads in-process metadata; it never captures audio.
        if ([shared boolForKey:@"MediaBloomHapticsAutoISRCV1"]) {
            MBGuestAppendHapticEvent(@"Fast Music Haptics sync enabled (0.5s checks)");
            [NSTimer scheduledTimerWithTimeInterval:0.5 repeats:YES block:^(NSTimer *timer) {
                if (![shared boolForKey:kMBGuestProbeEnabled] ||
                    ![shared boolForKey:@"MediaBloomHapticsAutoISRCV1"]) {
                    [timer invalidate];
                    return;
                }
                MBMHFastRefreshNowPlaying();
                MBMHUpdateGuestOverlay();
            }];
        }
        [NSTimer scheduledTimerWithTimeInterval:2.0 repeats:YES block:^(NSTimer *timer) {
            [shared synchronize];
            if (![shared boolForKey:kMBGuestProbeEnabled]) {
                [timer invalidate];
                return;
            }
            MBGuestInspectNowPlaying();
        }];
    });
}
