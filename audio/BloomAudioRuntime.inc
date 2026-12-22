// BloomAudio v0.2 experimental, compiled ONLY into the MediaBloom edition.
// It does not change iOS system volume or output routes.
// Opted-in, user-classified media guests and known media applications.
// The runtime hooks are opt-in and default OFF until enabled in MediaBloom.
// This is a narrow AVFoundation proof of concept, not universal audio capture.

#include <math.h>
#include <objc/runtime.h>
#include <dlfcn.h>

static const char kMBAudioBaseVolumeKey = 0;
static NSHashTable *gMBAudioObjects;
static NSString *gMBAudioGuest;
static float gMBAudioLastAppliedGain = 1.0f;
static void MBStartVolumeOverlay(void);
static IMP gMBAudioAVPlayerSetVolume;
static IMP gMBAudioAVPlayerPlay;
static IMP gMBAudioAVPlayerSetRate;
static IMP gMBAudioAVAudioPlayerSetVolume;
static IMP gMBAudioAVAudioPlayerPlay;
static IMP gMBAudioAVRendererSetVolume;

static float MBClampVolume(float value) {
    if (!isfinite(value)) return 1.0f;
    if (value < 0.0f) return 0.0f;
    if (value > 1.0f) return 1.0f;
    return value;
}

static BOOL MBIsSupportedGuest(NSString *identifier) {
    NSString *name = identifier.lowercaseString;
    if (!name.length) return NO;
    NSString *tag = [NSUserDefaults.lcSharedDefaults stringForKey:
        [@"BloomBoxMediaTagV1." stringByAppendingString:name]];
    if ([tag isEqualToString:@"none"]) return NO;
    if ([tag isEqualToString:@"music"] || [tag isEqualToString:@"video"]) return YES;
    // This only allows discovery; an actual supported player must be observed.
    NSArray *mediaIDs = @[@"com.google.ios.youtube", @"com.google.ios.youtubemusic",
        @"com.spotify.client", @"org.videolan.vlc-ios", @"com.apple.music",
        @"com.amazon.mp3", @"com.soundcloud.touchapp", @"com.deezer.deezer",
        @"com.tidal", @"com.netflix.netflix", @"com.amazon.aiv", @"com.twitch.twitch",
        @"tv.twitch", @"com.plexapp.plex", @"com.firecore.infuse", @"com.disney.disneyplus"];
    return [mediaIDs containsObject:name];
}

static BOOL MBIsMediaHost(void) {
    // lcMainBundle may be LiveProcess.appex; its identifier retains our
    // distinct host prefix, while the primary BloomBox never has it.
    NSString *idString = NSUserDefaults.lcMainBundle.bundleIdentifier.lowercaseString;
    return [idString hasPrefix:@"com.kdt.bloomboxmedia"];
}

static float MBCurrentGain(void) {
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    if (![shared boolForKey:@"MediaBloomAudioProbeEnabledV1"]) return 1.0f;
    NSString *key = [@"MediaBloomAudioGainV1." stringByAppendingString:gMBAudioGuest ?: @""];
    id value = [shared objectForKey:key];
    float slider = [value respondsToSelector:@selector(floatValue)]
        ? MBClampVolume([value floatValue]) : 1.0f;
    // Human hearing does not interpret raw PCM/AVPlayer amplitude linearly.
    // A 50% control used to mean 0.50 signal (-6 dB) and felt too weak.
    // The exponent creates a stronger but smooth 0..100% attenuation curve.
    // 100% is unity, and 0% remains true silence; never amplify > 1.0.
    if (slider < 0.0001f) return 0.0f;
    return powf(slider, 2.6f);
}


// Optional per-app boost. Never pass values above unity to native volume setters.
#import <AVFoundation/AVFoundation.h>
#import <MediaToolbox/MediaToolbox.h>
#include <stdatomic.h>
static _Atomic(int) MBBoostPercent = 100;
static _Atomic(int) MBPreparedBoostTaps = 0;
static const char MBMixKey = 0;
static __typeof__(&MTAudioProcessingTapGetSourceAudio) MBReadSource;
static __typeof__(&MTAudioProcessingTapGetStorage) MBStorage;
static __typeof__(&MTAudioProcessingTapCreate) MBCreateTap;

static void MBPrepareBoost(MTAudioProcessingTapRef tap, CMItemCount frames,
                           const AudioStreamBasicDescription *format) {
    BOOL *valid = MBStorage(tap);
    if (!valid) return;
    BOOL previous = *valid;
    *valid = format->mFormatID == kAudioFormatLinearPCM &&
        (format->mFormatFlags & kAudioFormatFlagIsFloat) &&
        !(format->mFormatFlags & kAudioFormatFlagIsBigEndian) &&
        format->mBitsPerChannel == 32 &&
        format->mBytesPerFrame == sizeof(float) *
            ((format->mFormatFlags & kAudioFormatFlagIsNonInterleaved) ? 1 : format->mChannelsPerFrame);
    if (*valid != previous) atomic_fetch_add_explicit(&MBPreparedBoostTaps,
        *valid ? 1 : -1, memory_order_relaxed);
}
static void MBInitBoost(MTAudioProcessingTapRef tap, void *info, void **storage) {
    *storage = calloc(1, sizeof(BOOL));
}
static void MBUnprepareBoost(MTAudioProcessingTapRef tap) {
    BOOL *valid = MBStorage(tap);
    if (valid && *valid) {
        *valid = NO;
        atomic_fetch_sub_explicit(&MBPreparedBoostTaps, 1, memory_order_relaxed);
    }
}
static void MBFreeBoost(MTAudioProcessingTapRef tap) {
    MBUnprepareBoost(tap);
    free(MBStorage(tap));
}

static inline float MBBoostSample(float sample, float gain) {
    if (!isfinite(sample)) return 0;
    float value = sample * gain;
    float excess = fabsf(value) - .88f;
    if (excess <= 0) return value;
    return copysignf(1.f - .0144f / (.12f + excess), value);
}

static void MBProcessBoost(MTAudioProcessingTapRef tap, CMItemCount requested,
                           MTAudioProcessingTapFlags flags, AudioBufferList *list,
                           CMItemCount *frames, MTAudioProcessingTapFlags *outFlags) {
    if (MBReadSource(tap, requested, list, outFlags, NULL, frames) != noErr) {
        *frames = 0;
        return;
    }
    BOOL *valid = MBStorage(tap);
    int percent = atomic_load_explicit(&MBBoostPercent, memory_order_relaxed);
    if (!valid || !*valid || percent <= 100 || *frames <= 0) return;
    for (UInt32 i=0; i<list->mNumberBuffers; i++) {
        AudioBuffer b = list->mBuffers[i];
        if (!b.mData) continue;
        size_t n = MIN((size_t)*frames * b.mNumberChannels, b.mDataByteSize / sizeof(float));
        float *samples = b.mData;
        for (size_t j=0; j<n; j++) samples[j] = MBBoostSample(samples[j], percent * .01f);
    }
}

// Only boost local, single-track unprotected playback without an app-owned mix.
static AVAssetTrack *MBLocalBoostTrack(AVPlayerItem *item) {
    if (!item || item.status != AVPlayerItemStatusReadyToPlay ||
        ![item.asset isKindOfClass:NSClassFromString(@"AVURLAsset")] ||
        ![(AVURLAsset *)item.asset URL].isFileURL || item.asset.hasProtectedContent) return nil;
    id owned = objc_getAssociatedObject(item, &MBMixKey);
    if (item.audioMix && item.audioMix != owned) return nil;
    AVAssetTrack *audio = nil;
    for (AVPlayerItemTrack *entry in item.tracks) {
        AVAssetTrack *track = entry.assetTrack;
        if (![track.mediaType isEqualToString:@"soun"]) continue;
        if (audio) return nil;
        audio = track;
    }
    return audio;
}

static BOOL MBUpdateBoostMix(id player, int percent) {
    if (![player isKindOfClass:NSClassFromString(@"AVPlayer")]) return NO;
    AVPlayerItem *item = [(AVPlayer *)player currentItem];
    if (!item) return NO;
    id owned = objc_getAssociatedObject(item, &MBMixKey);
    if (owned && item.audioMix == owned) {
        if (percent > 100) return YES;
        item.audioMix = nil;
    }
    if (owned) objc_setAssociatedObject(item, &MBMixKey, nil, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    if (percent <= 100) return NO;
    AVAssetTrack *audio = MBLocalBoostTrack(item);
    if (!audio) return NO;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        void *lib = dlopen("/System/Library/Frameworks/MediaToolbox.framework/MediaToolbox", RTLD_NOW);
        if (!lib) return;
        MBReadSource = (__typeof__(MBReadSource))dlsym(lib, "MTAudioProcessingTapGetSourceAudio");
        MBStorage = (__typeof__(MBStorage))dlsym(lib, "MTAudioProcessingTapGetStorage");
        MBCreateTap = (__typeof__(MBCreateTap))dlsym(lib, "MTAudioProcessingTapCreate");
    });
    if (!MBReadSource || !MBStorage || !MBCreateTap) return NO;
    // MediaToolbox's callback struct uses a packed ABI. A constant aggregate
    // can put unaligned function-pointer relocations into Mach-O __const.
    // Write the actual callbacks into a local struct at runtime instead.
    MTAudioProcessingTapCallbacks callbacks = {0};
    volatile MTAudioProcessingTapCallbacks *fields = &callbacks;
    fields->version = kMTAudioProcessingTapCallbacksVersion_0;
    fields->init = MBInitBoost;
    fields->finalize = MBFreeBoost;
    fields->prepare = MBPrepareBoost;
    fields->unprepare = MBUnprepareBoost;
    fields->process = MBProcessBoost;
    MTAudioProcessingTapRef tap = NULL;
    if (MBCreateTap(NULL, &callbacks, kMTAudioProcessingTapCreationFlag_PostEffects, &tap) != noErr || !tap) return NO;
    AVMutableAudioMixInputParameters *params = [NSClassFromString(@"AVMutableAudioMixInputParameters")
        audioMixInputParametersWithTrack:audio];
    params.audioTapProcessor = tap;
    CFRelease(tap);
    AVMutableAudioMix *mix = [NSClassFromString(@"AVMutableAudioMix") audioMix];
    if (!params || !mix) return NO;
    mix.inputParameters = @[params];
    item.audioMix = mix;
    objc_setAssociatedObject(item, &MBMixKey, item.audioMix, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    return item.audioMix != nil;
}

static float MBOutputVolume(id player, float base) {
    // Native volume setters accept at most unity. Only our own PCM tap
    // may amplify; never substitute a misleading boost on other players.
    return MBClampVolume(base) * MBCurrentGain();
}

static float MBRequestedBaseVolume(id player) {
    NSNumber *stored = objc_getAssociatedObject(player, &kMBAudioBaseVolumeKey);
    return stored ? MBClampVolume(stored.floatValue) : 1.0f;
}

static void MBSetOriginalVolume(id player, float requestedVolume) {
    float volume = MBOutputVolume(player, requestedVolume);
    Class avPlayer = NSClassFromString(@"AVPlayer");
    Class avAudioPlayer = NSClassFromString(@"AVAudioPlayer");
    Class avRenderer = NSClassFromString(@"AVSampleBufferAudioRenderer");
    if (gMBAudioAVPlayerSetVolume && [player isKindOfClass:avPlayer]) {
        ((void(*)(id, SEL, float))gMBAudioAVPlayerSetVolume)(player, @selector(setVolume:), volume);
    } else if (gMBAudioAVAudioPlayerSetVolume && [player isKindOfClass:avAudioPlayer]) {
        ((void(*)(id, SEL, float))gMBAudioAVAudioPlayerSetVolume)(player, @selector(setVolume:), volume);
    } else if (gMBAudioAVRendererSetVolume && [player isKindOfClass:avRenderer]) {
        ((void(*)(id, SEL, float))gMBAudioAVRendererSetVolume)(player, @selector(setVolume:), volume);
    }
}

static BOOL MBHasLivePlayer(void) {
    if (!MBIsMediaHost() || !gMBAudioGuest.length ||
        ![gMBAudioGuest isEqualToString:NSUserDefaults.lcGuestAppId.lowercaseString] ||
        ![NSUserDefaults.lcSharedDefaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]) return NO;
    for (id player in gMBAudioObjects.allObjects) {
        if ((gMBAudioAVPlayerSetVolume && [player isKindOfClass:NSClassFromString(@"AVPlayer")]) ||
            (gMBAudioAVAudioPlayerSetVolume && [player isKindOfClass:NSClassFromString(@"AVAudioPlayer")]) ||
            (gMBAudioAVRendererSetVolume && [player isKindOfClass:NSClassFromString(@"AVSampleBufferAudioRenderer")]))
            return YES;
    }
    return NO;
}

static float MBMaximumGuestLevel(void) {
    if (!MBHasLivePlayer()) return 1.f;
    for (id player in gMBAudioObjects.allObjects) {
        if ([player isKindOfClass:NSClassFromString(@"AVPlayer")] &&
            MBLocalBoostTrack([(AVPlayer *)player currentItem])) return 2.f;
    }
    return 1.f;
}

static float MBDisplayedGuestLevel(void) {
    id raw = [NSUserDefaults.lcSharedDefaults objectForKey:
        [@"MediaBloomAudioGainV1." stringByAppendingString:gMBAudioGuest ?: @""]];
    float gain = [raw respondsToSelector:@selector(floatValue)] ? MBClampVolume([raw floatValue]) : 1.f;
    if (gain >= .999f && MBMaximumGuestLevel() > 1.f &&
        atomic_load_explicit(&MBPreparedBoostTaps, memory_order_relaxed) > 0)
        return MAX(gain, atomic_load(&MBBoostPercent) / 100.f);
    return gain;
}

static void MBApplyLiveGain(void) {
    // All UI callers and the refresh timer execute on the main queue.
    NSUserDefaults *defaults = NSUserDefaults.lcSharedDefaults;
    float gain = MBCurrentGain();
    NSString *boostKey = [@"MediaBloomBoostV1." stringByAppendingString:gMBAudioGuest ?: @""];
    int requested = [defaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]
        ? (int)MAX(100, MIN(200, [defaults integerForKey:boostKey])) : 100;
    if (requested <= 100 && atomic_load(&MBBoostPercent) <= 100 &&
        fabsf(gain - gMBAudioLastAppliedGain) < .001f) return;
    BOOL hasMix = NO;
    NSArray *players = gMBAudioObjects.allObjects;
    for (id player in players) {
        if (requested > 100 || atomic_load(&MBBoostPercent) > 100)
            hasMix |= MBUpdateBoostMix(player, requested);
    }
    int effective = hasMix ? requested : 100;
    int previous = atomic_exchange(&MBBoostPercent, effective);
    BOOL changed = previous != effective || fabsf(gain - gMBAudioLastAppliedGain) >= .001f;
    gMBAudioLastAppliedGain = gain;
    if (changed) for (id player in players)
        MBSetOriginalVolume(player, MBRequestedBaseVolume(player));
}

static void MBSetGuestLevel(float requested) {
    if (!MBHasLivePlayer()) return;
    float level = isfinite(requested) ? MAX(0.f, MIN(MBMaximumGuestLevel(), requested)) : 1.f;
    NSUserDefaults *defaults = NSUserDefaults.lcSharedDefaults;
    [defaults setFloat:MIN(1.f, level) forKey:
        [@"MediaBloomAudioGainV1." stringByAppendingString:gMBAudioGuest]];
    [defaults setInteger:(NSInteger)lroundf(MAX(1.f, level)*100.f) forKey:
        [@"MediaBloomBoostV1." stringByAppendingString:gMBAudioGuest]];
    MBApplyLiveGain();
}

static void MBTrackPlayer(id player) {
    // Players must not be retained by the tweak. All timers and tracking
    // stay on the main queue; UIKit media playback must never be blocked.
    if ([NSThread isMainThread]) {
        [gMBAudioObjects addObject:player];
    } else {
        __weak id weakPlayer = player;
        dispatch_async(dispatch_get_main_queue(), ^{
            id strongPlayer = weakPlayer;
            if (strongPlayer) [gMBAudioObjects addObject:strongPlayer];
        });
    }
}

static void MBAVPlayerSetVolume(id player, SEL selector, float volume) {
    float base = MBClampVolume(volume);
    objc_setAssociatedObject(player, &kMBAudioBaseVolumeKey, @(base), OBJC_ASSOCIATION_RETAIN);
    MBTrackPlayer(player);
    ((void(*)(id,SEL,float))gMBAudioAVPlayerSetVolume)(
        player, selector, MBOutputVolume(player, base));
}
static void MBAVAudioPlayerSetVolume(id player, SEL selector, float volume) {
    float base = MBClampVolume(volume);
    objc_setAssociatedObject(player, &kMBAudioBaseVolumeKey, @(base), OBJC_ASSOCIATION_RETAIN);
    MBTrackPlayer(player);
    ((void(*)(id,SEL,float))gMBAudioAVAudioPlayerSetVolume)(
        player, selector, MBOutputVolume(player, base));
}
static void MBAVRendererSetVolume(id player, SEL selector, float volume) {
    float base = MBClampVolume(volume);
    objc_setAssociatedObject(player, &kMBAudioBaseVolumeKey, @(base), OBJC_ASSOCIATION_RETAIN);
    MBTrackPlayer(player);
    ((void(*)(id,SEL,float))gMBAudioAVRendererSetVolume)(
        player, selector, MBOutputVolume(player, base));
}

static void MBAVPlayerPlay(id player, SEL selector) {
    MBTrackPlayer(player);
    MBSetOriginalVolume(player, MBRequestedBaseVolume(player));
    ((void(*)(id,SEL))gMBAudioAVPlayerPlay)(player, selector);
}
static void MBAVPlayerSetRate(id player, SEL selector, float rate) {
    MBTrackPlayer(player);
    MBSetOriginalVolume(player, MBRequestedBaseVolume(player));
    ((void(*)(id,SEL,float))gMBAudioAVPlayerSetRate)(player, selector, rate);
}
static BOOL MBAVAudioPlayerPlay(id player, SEL selector) {
    MBTrackPlayer(player);
    MBSetOriginalVolume(player, MBRequestedBaseVolume(player));
    return ((BOOL(*)(id,SEL))gMBAudioAVAudioPlayerPlay)(player, selector);
}

static IMP MBHookInstanceMethod(NSString *className, SEL selector, IMP replacement) {
    Class cls = NSClassFromString(className);
    if (!cls) return NULL;
    Method m = class_getInstanceMethod(cls, selector);
    if (!m) return NULL;
    return method_setImplementation(m, replacement);
}

static void MBInstallAudioHooks(void) {
    if (!MBIsMediaHost()) return;
    NSString *guest = NSUserDefaults.lcGuestAppId;
    if (!MBIsSupportedGuest(guest)) return;
    if (![NSUserDefaults.lcSharedDefaults boolForKey:@"MediaBloomAudioProbeEnabledV1"]) {
        NSLog(@"[BloomAudio] disabled for %@", guest);
        return;
    }

    dispatch_async(dispatch_get_main_queue(), ^{
        // Explicitly load AVFoundation only in supported opted-in Media guests.
        // On a future framework API change, missing selectors are simply skipped.
        dlopen("/System/Library/Frameworks/AVFoundation.framework/AVFoundation", RTLD_LAZY);
        gMBAudioGuest = [guest.lowercaseString copy];
        gMBAudioObjects = [NSHashTable weakObjectsHashTable];
        gMBAudioLastAppliedGain = MBCurrentGain();
        gMBAudioAVPlayerSetVolume = MBHookInstanceMethod(
            @"AVPlayer", @selector(setVolume:), (IMP)MBAVPlayerSetVolume);
        gMBAudioAVPlayerPlay = MBHookInstanceMethod(
            @"AVPlayer", @selector(play), (IMP)MBAVPlayerPlay);
        gMBAudioAVPlayerSetRate = MBHookInstanceMethod(
            @"AVPlayer", @selector(setRate:), (IMP)MBAVPlayerSetRate);
        gMBAudioAVAudioPlayerSetVolume = MBHookInstanceMethod(
            @"AVAudioPlayer", @selector(setVolume:), (IMP)MBAVAudioPlayerSetVolume);
        gMBAudioAVAudioPlayerPlay = MBHookInstanceMethod(
            @"AVAudioPlayer", @selector(play), (IMP)MBAVAudioPlayerPlay);
        gMBAudioAVRendererSetVolume = MBHookInstanceMethod(
            @"AVSampleBufferAudioRenderer", @selector(setVolume:), (IMP)MBAVRendererSetVolume);

        // Shared defaults may be changed by MediaBloom while a guest is playing.
        // Reapply through original setters, never recursively through hooks.
        [NSTimer scheduledTimerWithTimeInterval:0.3 repeats:YES block:^(NSTimer *timer) {
            // A Control Center App Intent runs in a DIFFERENT process.
            // Refresh the shared suite before sampling its new gain value.
            [NSUserDefaults.lcSharedDefaults synchronize];
            MBApplyLiveGain();
        }];
        // UIKit volume bubble lives in the same guest scene. Unlike the
        // launcher slider, it stays reachable while content is playing.
        MBStartVolumeOverlay();
        NSLog(@"[BloomAudio] installed for %@ (AVPlayer=%d, AudioPlayer=%d, Renderer=%d)",
              guest, gMBAudioAVPlayerSetVolume != NULL,
              gMBAudioAVAudioPlayerSetVolume != NULL,
              gMBAudioAVRendererSetVolume != NULL);
    });
}
