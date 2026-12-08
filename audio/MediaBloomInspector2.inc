// BloomAudio Inspector 2.1 — opt-in, Spotify only, diagnostic counters.
// No samples read, retained, recorded, modified or transmitted. No microphone.
// Optional tracing forwards the original calls unchanged; no render interception.
#import <AudioToolbox/AudioToolbox.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <math.h>

static NSString * const kMBI2Enabled = @"MediaBloomInspector2Enabled";
static NSString * const kMBI2Trace = @"MediaBloomInspector2Trace";
static NSString * const kMBI2Log = @"MediaBloomInspector2Log";
static _Atomic(uint64_t) gMBI2Starts, gMBI2Stops, gMBI2Init, gMBI2CallbackSets, gMBI2QueueStarts, gMBI2QueueStops;
static _Atomic(uint64_t) gMBI2SampleRate, gMBI2Channels, gMBI2Format, gMBI2Bits, gMBI2Flags, gMBI2FormatReads;
static OSStatus (*gMBI2Start)(AudioUnit);
static OSStatus (*gMBI2Stop)(AudioUnit);
static OSStatus (*gMBI2Initialize)(AudioUnit);
static OSStatus (*gMBI2Set)(AudioUnit, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement, const void *, UInt32);
static OSStatus (*gMBI2Get)(AudioUnit, AudioUnitPropertyID, AudioUnitScope, AudioUnitElement, void *, UInt32 *);
static OSStatus (*gMBI2QStart)(AudioQueueRef, const AudioTimeStamp *);
static OSStatus (*gMBI2QStop)(AudioQueueRef, Boolean);
static NSString *gMBI2TraceStatus = @"Off (passive mode)";
static NSString *gMBI2Identity = @"Guest image not located";
static NSMutableArray<NSString *> *gMBI2Lines;
static NSString *gMBI2Last;
static uint64_t gMBI2PrevStarts, gMBI2PrevStops, gMBI2PrevQueueStarts, gMBI2PrevQueueStops;

static void MBI2Count(_Atomic(uint64_t) *v) {
    atomic_fetch_add_explicit(v, 1, memory_order_relaxed);
}
static uint64_t MBI2Read(_Atomic(uint64_t) *v) {
    return atomic_load_explicit(v, memory_order_relaxed);
}
static void MBI2ReadFormat(AudioUnit unit) {
    if (!gMBI2Get) return;
    AudioStreamBasicDescription f = {0};
    UInt32 size = sizeof(f);
    // Query only the output unit's client-side input format on bus zero.
    if (gMBI2Get(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0, &f, &size) != noErr ||
        size != sizeof(f) || !isfinite(f.mSampleRate) || f.mSampleRate <= 0 || f.mSampleRate > 768000) return;
    atomic_store_explicit(&gMBI2SampleRate, (uint64_t)f.mSampleRate, memory_order_relaxed);
    atomic_store_explicit(&gMBI2Channels, f.mChannelsPerFrame, memory_order_relaxed);
    atomic_store_explicit(&gMBI2Format, f.mFormatID, memory_order_relaxed);
    atomic_store_explicit(&gMBI2Bits, f.mBitsPerChannel, memory_order_relaxed);
    atomic_store_explicit(&gMBI2Flags, f.mFormatFlags, memory_order_relaxed);
    MBI2Count(&gMBI2FormatReads);
}
static OSStatus MBI2Start(AudioUnit unit) {
    OSStatus result = gMBI2Start(unit);
    if (result == noErr) { MBI2Count(&gMBI2Starts); MBI2ReadFormat(unit); }
    return result;
}
static OSStatus MBI2Stop(AudioUnit unit) {
    OSStatus result = gMBI2Stop(unit);
    if (result == noErr) MBI2Count(&gMBI2Stops);
    return result;
}
static OSStatus MBI2Initialize(AudioUnit unit) {
    OSStatus result = gMBI2Initialize(unit);
    if (result == noErr) MBI2Count(&gMBI2Init);
    return result;
}
static OSStatus MBI2Set(AudioUnit unit, AudioUnitPropertyID property, AudioUnitScope scope,
                        AudioUnitElement element, const void *data, UInt32 size) {
    OSStatus result = gMBI2Set(unit, property, scope, element, data, size);
    if (result == noErr && property == kAudioUnitProperty_SetRenderCallback) MBI2Count(&gMBI2CallbackSets);
    return result;
}
static OSStatus MBI2QStart(AudioQueueRef queue, const AudioTimeStamp *time) {
    OSStatus result = gMBI2QStart(queue, time);
    if (result == noErr) MBI2Count(&gMBI2QueueStarts);
    return result;
}
static OSStatus MBI2QStop(AudioQueueRef queue, Boolean immediate) {
    OSStatus result = gMBI2QStop(queue, immediate);
    if (result == noErr) MBI2Count(&gMBI2QueueStops);
    return result;
}

// Read UUID from a bounded ARM64 Mach-O header, without mutating the image.
static const uint8_t *MBI2ImageUUID(const struct mach_header *raw) {
    if (!raw || raw->magic != MH_MAGIC_64 || raw->cputype != CPU_TYPE_ARM64) return NULL;
    const struct mach_header_64 *h = (const struct mach_header_64 *)raw;
    if ((h->filetype != MH_EXECUTE && h->filetype != MH_DYLIB && h->filetype != MH_BUNDLE) ||
        h->sizeofcmds > 1024*1024 || h->ncmds > h->sizeofcmds / sizeof(struct load_command)) return NULL;
    const uint8_t *cursor = (const uint8_t *)(h + 1);
    size_t remaining = h->sizeofcmds;
    for (uint32_t i=0; i<h->ncmds; i++) {
        if (remaining < sizeof(struct load_command)) return NULL;
        const struct load_command *cmd = (const struct load_command *)cursor;
        if (cmd->cmdsize < sizeof(*cmd) || cmd->cmdsize > remaining || cmd->cmdsize % 8) return NULL;
        if (cmd->cmd == LC_UUID) {
            return cmd->cmdsize == sizeof(struct uuid_command)
                ? ((const struct uuid_command *)cmd)->uuid : NULL;
        }
        cursor += cmd->cmdsize; remaining -= cmd->cmdsize;
    }
    return NULL;
}
static BOOL MBI2AllowedUUID(const uint8_t *actual) {
    static const uint8_t original[16] = {
        0xe6,0xa0,0x2a,0xc3,0x68,0x48,0x37,0x98,0x93,0x54,0x25,0x9c,0xb0,0xf3,0x81,0xe9
    };
    if (!actual) return NO;
    // LCChangeMachOUUID increments only byte zero when cloning a guest.
    // Accept the original and exactly one documented increment, never an arbitrary UUID.
    return memcmp(actual + 1, original + 1, 15) == 0 &&
        (actual[0] == original[0] || actual[0] == (uint8_t)(original[0] + 1));
}
static const struct mach_header *MBI2FindGuest(void) {
    NSBundle *bundle = NSBundle.mainBundle;
    NSString *expected = bundle.executablePath.stringByResolvingSymlinksInPath;
    NSString *version = [bundle objectForInfoDictionaryKey:@"CFBundleVersion"];
    if (!expected.length) return NULL;
    const struct mach_header *verified = NULL;
    NSMutableArray<NSString *> *found = [NSMutableArray array];
    for (uint32_t i=0; i<_dyld_image_count(); i++) {
        const char *name = _dyld_get_image_name(i);
        if (!name) continue;
        NSString *path = [@(name) stringByResolvingSymlinksInPath];
        // Log only the executable basename, UUID and whether it matched the guest path.
        BOOL pathMatches = [path isEqualToString:expected];
        if (!pathMatches && ![path.lastPathComponent isEqualToString:@"Spotify"]) continue;
        const struct mach_header *candidate = _dyld_get_image_header(i);
        const uint8_t *uuid = MBI2ImageUUID(candidate);
        NSString *value = uuid ? [[[NSUUID alloc] initWithUUIDBytes:uuid] UUIDString] : @"unavailable";
        if (found.count < 8) [found addObject:[NSString stringWithFormat:@"%@ UUID=%@ pathMatch=%@",
            path.lastPathComponent, value, pathMatches ? @"yes" : @"no"]];
        if (pathMatches && [version isEqualToString:@"920602785"] && MBI2AllowedUUID(uuid)) {
            if (verified) { verified = NULL; break; } // Ambiguous images fail closed.
            verified = candidate;
        }
    }
    gMBI2Identity = [NSString stringWithFormat:@"Spotify build=%@ executable=%@ | %@",
        version ?: @"unknown", expected.lastPathComponent, found.count ? [found componentsJoinedByString:@" | "] : @"no candidate image"];
    return verified;
}
typedef void (*MBI2Rebind)(const struct mach_header_64 *, void *, void *, bool (*)(const struct mach_header_64 *));
static void MBI2InstallTrace(void) {
    MBI2Rebind rebind = (MBI2Rebind)dlsym(RTLD_DEFAULT, "litehook_rebind_symbol");
    if (!rebind) { gMBI2TraceStatus = @"LiteHook unavailable; passive only"; return; }
    const struct mach_header *header = MBI2FindGuest();
    if (!header) { gMBI2TraceStatus = @"Spotify UUID, build or executable path not verified; passive only"; return; }
    void *audio = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_LAZY|RTLD_LOCAL);
    if (!audio) { gMBI2TraceStatus = @"AudioToolbox unavailable; passive only"; return; }
    gMBI2Get = (__typeof__(gMBI2Get))dlsym(audio, "AudioUnitGetProperty");
    // Never patch a shared-cache function, only import slots in the verified guest.
    // LiteHook returns void, so nonzero counters (not installation) prove calls.
#define MBI2_BIND(symbol, original, wrapper) do { \
    original = (__typeof__(original))dlsym(audio, symbol); \
    if (original) rebind((const struct mach_header_64 *)header, (void *)original, (void *)wrapper, NULL); \
} while (0)
    MBI2_BIND("AudioOutputUnitStart", gMBI2Start, MBI2Start);
    MBI2_BIND("AudioOutputUnitStop", gMBI2Stop, MBI2Stop);
    MBI2_BIND("AudioUnitInitialize", gMBI2Initialize, MBI2Initialize);
    MBI2_BIND("AudioUnitSetProperty", gMBI2Set, MBI2Set);
    MBI2_BIND("AudioQueueStart", gMBI2QStart, MBI2QStart);
    MBI2_BIND("AudioQueueStop", gMBI2QStop, MBI2QStop);
#undef MBI2_BIND
    gMBI2TraceStatus = @"Verified Spotify 9.2.6 imports; trace attempted";
}
static id MBI2Object(id object, SEL sel) {
    return [object respondsToSelector:sel] ? ((id(*)(id,SEL))objc_msgSend)(object,sel) : nil;
}
static void MBI2Collect(void) {
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    if (![shared boolForKey:kMBI2Enabled] || MBUniversalGuestSafe(NSUserDefaults.lcGuestAppId)) return;
    id session = MBI2Object(NSClassFromString(@"AVAudioSession"), @selector(sharedInstance));
    id route = MBI2Object(session, @selector(currentRoute));
    NSMutableArray *ports = [NSMutableArray array];
    for (id port in MBI2Object(route, @selector(outputs))) {
        id type = MBI2Object(port, @selector(portType)); if (type) [ports addObject:type];
    }
    id center = MBI2Object(NSClassFromString(@"MPNowPlayingInfoCenter"), @selector(defaultCenter));
    id candidate = MBI2Object(center, @selector(nowPlayingInfo));
    NSDictionary *info = [candidate isKindOfClass:NSDictionary.class] ? candidate : @{};
    NSString * const *key = (NSString * const *)dlsym(RTLD_DEFAULT, "MPNowPlayingInfoPropertyPlaybackRate");
    id rate = key && *key ? info[*key] : nil;
    NSString *play = [rate respondsToSelector:@selector(doubleValue)] ? ([rate doubleValue] > 0 ? @"playing" : @"paused") : @"unknown";
    NSUInteger av = 0, players = 0, mixers = 0, active = 0, activeAudio = 0;
    float playerVolume = -1;
    BOOL playerAdvancing = NO;
    static __weak id previousPlayer;
    static double previousTime = -1;
    for (id p in gMBAudioObjects.allObjects) {
        if ([p isKindOfClass:NSClassFromString(@"AVPlayer")]) {
            av++;
            SEL sel = NSSelectorFromString(@"rate");
            if ([p respondsToSelector:sel] && ((float(*)(id,SEL))objc_msgSend)(p,sel) > 0) active++;
        } else if ([p isKindOfClass:NSClassFromString(@"AVAudioPlayer")]) {
            players++;
            BOOL playing = [p respondsToSelector:@selector(isPlaying)] &&
                ((BOOL(*)(id,SEL))objc_msgSend)(p,@selector(isPlaying));
            if (playing) activeAudio++;
            if (players == 1) {
                if ([p respondsToSelector:@selector(volume)]) playerVolume = ((float(*)(id,SEL))objc_msgSend)(p,@selector(volume));
                double current = [p respondsToSelector:@selector(currentTime)]
                    ? ((double(*)(id,SEL))objc_msgSend)(p,@selector(currentTime)) : -1;
                playerAdvancing = previousPlayer == p && previousTime >= 0 && current > previousTime + 0.01;
                previousPlayer = p;
                previousTime = current;
            }
        } else if ([p isKindOfClass:NSClassFromString(@"AVAudioMixerNode")]) mixers++;
    }
    uint64_t starts = MBI2Read(&gMBI2Starts), stops = MBI2Read(&gMBI2Stops);
    uint64_t qs = MBI2Read(&gMBI2QueueStarts), qe = MBI2Read(&gMBI2QueueStops);
    double sr = [session respondsToSelector:@selector(sampleRate)] ? ((double(*)(id,SEL))objc_msgSend)(session,@selector(sampleRate)) : 0;
    NSString *summary = [NSString stringWithFormat:
        @"NowPlaying=%@ | route=%@ | session=%.0fHz | AVPlayer=%lu (active=%lu) | AVAudioPlayer=%lu (playing=%lu firstVolume=%.3f firstAdvancing=%@) | mixer=%lu | tracked=%lu | gain=%.3f\nAU starts=%llu stops=%llu init=%llu callback registrations=%llu | Queue starts=%llu stops=%llu | format reads=%llu rate=%llu channels=%llu format=0x%08llx bits=%llu flags=0x%llx",
        play, [ports componentsJoinedByString:@","], sr, (unsigned long)av, (unsigned long)active, (unsigned long)players,
        (unsigned long)activeAudio, playerVolume, playerAdvancing ? @"yes" : @"no", (unsigned long)mixers, (unsigned long)gMBAudioObjects.count, MBCurrentGain(),
        (unsigned long long)starts,(unsigned long long)stops,(unsigned long long)MBI2Read(&gMBI2Init),
        (unsigned long long)MBI2Read(&gMBI2CallbackSets),(unsigned long long)qs,(unsigned long long)qe,
        (unsigned long long)MBI2Read(&gMBI2FormatReads),(unsigned long long)MBI2Read(&gMBI2SampleRate),
        (unsigned long long)MBI2Read(&gMBI2Channels),(unsigned long long)MBI2Read(&gMBI2Format),
        (unsigned long long)MBI2Read(&gMBI2Bits),(unsigned long long)MBI2Read(&gMBI2Flags)];
    if (![summary isEqualToString:gMBI2Last]) {
        NSString *event = (starts > gMBI2PrevStarts || stops > gMBI2PrevStops) ? @"AudioUnit lifecycle observed" :
            (qs > gMBI2PrevQueueStarts || qe > gMBI2PrevQueueStops) ? @"AudioQueue lifecycle observed" : @"State changed";
        [gMBI2Lines addObject:[NSString stringWithFormat:@"%@ | %@\n%@", NSDate.date, event, summary]];
        gMBI2Last = [summary copy];
        if (gMBI2Lines.count > 30) [gMBI2Lines removeObjectAtIndex:0];
        [shared setObject:[NSString stringWithFormat:@"BloomAudio Inspector 2.1\n%@\n%@\n%@",
            gMBI2TraceStatus, gMBI2Identity, [gMBI2Lines componentsJoinedByString:@"\n\n"]] forKey:kMBI2Log];
        [shared synchronize];
    }
    gMBI2PrevStarts=starts; gMBI2PrevStops=stops; gMBI2PrevQueueStarts=qs; gMBI2PrevQueueStops=qe;
}
static void MBInstallInspector2(void) {
    if (!MBIsMediaHost() || ![NSUserDefaults.lcGuestAppId.lowercaseString isEqualToString:@"com.spotify.client"] ||
        MBUniversalGuestSafe(NSUserDefaults.lcGuestAppId)) return;
    NSUserDefaults *shared = NSUserDefaults.lcSharedDefaults;
    [shared synchronize];
    if (![shared boolForKey:kMBI2Enabled]) return;
    if ([shared boolForKey:kMBI2Trace]) MBI2InstallTrace();
    else (void)MBI2FindGuest();
    dispatch_async(dispatch_get_main_queue(), ^{
        gMBI2Lines = [NSMutableArray array];
        MBI2Collect();
        [NSTimer scheduledTimerWithTimeInterval:1.0 repeats:YES block:^(NSTimer *timer) {
            if (![shared boolForKey:kMBI2Enabled] || MBUniversalGuestSafe(NSUserDefaults.lcGuestAppId)) {
                [timer invalidate]; return;
            }
            MBI2Collect();
        }];
    });
}
