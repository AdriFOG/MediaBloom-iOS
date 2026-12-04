// macOS CI exercises the production receiver with a real local AVPlayer.
// The audio-only fixture below makes stopped/paused/refused play deterministic.
@import Foundation;
@import AVFoundation;
#include <assert.h>
#import "../controls/GameBoxTransport.h"

@interface NSUserDefaults (BridgeTest)
+ (NSUserDefaults *)lcSharedDefaults;
@end
@implementation NSUserDefaults (BridgeTest)
+ (NSUserDefaults *)lcSharedDefaults { return NSUserDefaults.standardUserDefaults; }
@end
static NSHashTable *gMBAudioObjects;
#import "../controls/GameBoxTransport.inc"

static void Pump(void) { [NSRunLoop.currentRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.035]]; }

static NSMutableDictionary *Sample(MBGameBoxTransport *transport, NSURL *url, double position, double rate) {
    NSDate *now = NSDate.date;
    NSMutableDictionary *s = [@{@"title":@"Bridge test", @"artist":@"Fixture", @"position":@(position),
        @"duration":@30, @"rate":@(rate), @"updatedAt":now, @"positionAt":now} mutableCopy];
    [transport sample:s commandURL:url];
    return s;
}

static NSString *Send(NSURL *url, NSString *action, NSDictionary *snapshot) {
    assert(snapshot[@"ticket"]);
    NSString *identifier = NSUUID.UUID.UUIDString;
    NSDictionary *command = @{@"id":identifier, @"issuedAt":NSDate.date, @"ticket":snapshot[@"ticket"], @"action":action};
    NSData *bytes = [NSPropertyListSerialization dataWithPropertyList:command format:NSPropertyListBinaryFormat_v1_0 options:0 error:nil];
    assert([bytes writeToURL:url atomically:YES]);
    return identifier;
}

static NSDictionary *UntilReceipt(MBGameBoxTransport *transport, NSURL *file, NSString *identifier, double rate) {
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:6];
    do {
        NSDictionary *state = Sample(transport, file, 1, rate);
        if ([state[@"ackID"] isEqual:identifier] && [state[@"ackStatus"] isEqual:@"confirmed"]) return state;
        Pump();
    } while (deadline.timeIntervalSinceNow > 0);
    NSLog(@"Timed out on receipt %@", identifier);
    abort();
}

static void TestAVPlayer(NSURL *video, NSURL *file) {
    // Keep the clock running without audio output or a service account.
    AVPlayer *player = [AVPlayer playerWithURL:video];
    player.automaticallyWaitsToMinimizeStalling = NO;
    [gMBAudioObjects addObject:player];
    [player play];
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:12];
    while (deadline.timeIntervalSinceNow > 0 && (player.timeControlStatus != AVPlayerTimeControlStatusPlaying ||
           !(CMTimeGetSeconds(player.currentTime) > 0.1))) Pump();
    assert(player.timeControlStatus == AVPlayerTimeControlStatusPlaying);
    MBGameBoxTransport *transport = [MBGameBoxTransport new];
    NSDictionary *state = Sample(transport, file, CMTimeGetSeconds(player.currentTime), 1);
    NSString *pauseID = Send(file, @"pause", state);
    state = UntilReceipt(transport, file, pauseID, 1);
    assert(player.timeControlStatus == AVPlayerTimeControlStatusPaused && [state[@"rate"] doubleValue] == 0);
    double pausedAt = CMTimeGetSeconds(player.currentTime);
    for (int i = 0; i < 8; ++i) Pump();
    assert(fabs(CMTimeGetSeconds(player.currentTime) - pausedAt) < 0.08);
    puts("PASS: AVPlayer pause receipt and stationary media clock");

    NSString *playID = Send(file, @"play", state);
    state = UntilReceipt(transport, file, playID, 0);
    assert([state[@"rate"] doubleValue] > 0 && player.timeControlStatus == AVPlayerTimeControlStatusPlaying);
    for (int i = 0; i < 12; ++i) Pump();
    assert(CMTimeGetSeconds(player.currentTime) > pausedAt + 0.1);
    puts("PASS: AVPlayer resume receipt and advancing media clock");
    [player pause];
    [gMBAudioObjects removeObject:player];
}

@interface FixtureSound : AVAudioPlayer
@property(nonatomic) BOOL running;
@property(nonatomic) BOOL rejectPlay;
@property(nonatomic) double position;
@property(nonatomic) NSUInteger pauseCalls;
@property(nonatomic) NSUInteger playCalls;
@end
@implementation FixtureSound
- (NSTimeInterval)duration { return 30; }
- (NSTimeInterval)currentTime { return self.position; }
- (BOOL)isPlaying { return self.running; }
- (BOOL)enableRate { return NO; }
- (void)pause { self.pauseCalls++; self.running = NO; }
- (BOOL)play { self.playCalls++; self.running = !self.rejectPlay; return self.running; }
@end

static void TestAudioAdapter(NSURL *wave, NSURL *file) {
    FixtureSound *p = [[FixtureSound alloc] initWithContentsOfURL:wave error:nil];
    FixtureSound *q = [[FixtureSound alloc] initWithContentsOfURL:wave error:nil];
    assert(p && q);
    MBGameBoxTransport *transport = [MBGameBoxTransport new];
    p.position = q.position = 8;
    [gMBAudioObjects addObject:p];
    assert(!Sample(transport, file, 8, 0)[@"ticket"]); // stopped sound cannot be resumed
    p.running = q.running = YES;
    assert(!Sample(transport, file, 23, 1)[@"ticket"]);
    [gMBAudioObjects addObject:q];
    assert([Sample(transport, file, 8, 1)[@"pauseDiagnostic"] isEqual:@"ambiguous"]);
    [gMBAudioObjects removeObject:q];
    NSDictionary *s = Sample(transport, file, 8, 1);
    Send(file, @"pause", s);
    s = Sample(transport, file, 8, 1);
    assert([s[@"ackStatus"] isEqual:@"confirmed"] && !p.running);
    Sample(transport, file, 8, 0);
    assert(p.pauseCalls == 1);
    Send(file, @"play", s);
    p.rejectPlay = YES;
    s = Sample(transport, file, 8, 0);
    assert([s[@"ackStatus"] isEqual:@"unsupported"] && !p.running);
    p.rejectPlay = NO;
    Send(file, @"play", s);
    s = Sample(transport, file, 8, 0);
    assert([s[@"ackStatus"] isEqual:@"confirmed"] && p.running && p.playCalls == 2);
    p.running = NO; p.position = 0;
    assert(!Sample(transport, file, 0, 0)[@"ticket"]);
    [gMBAudioObjects removeObject:p];
    puts("PASS: audio adapter pause, refused resume, confirmed resume, stopped, ambiguous, mismatched and duplicate");
}

int main(int argc, const char **argv) {
    @autoreleasepool {
        assert(argc == 4);
        [NSUserDefaults.lcSharedDefaults setBool:YES forKey:@"MediaBloomAudioProbeEnabledV1"];
        gMBAudioObjects = [NSHashTable weakObjectsHashTable];
        NSURL *file = [NSURL fileURLWithPath:@(argv[3])];
        TestAVPlayer([NSURL fileURLWithPath:@(argv[1])], file);
        TestAudioAdapter([NSURL fileURLWithPath:@(argv[2])], file);
        NSArray *song = @[@"Bridge test", @"Fixture"];
        assert(MBIdentifyItem(@{MPMediaItemPropertyTitle:@"Other"}, song) == MBConflictingItem);
        assert(MBIdentifyItem(@{MPMediaItemPropertyTitle:@"Bridge test"}, song) == MBUnlabelledItem);
        NSDictionary *exact = @{MPMediaItemPropertyTitle:@"Bridge test", MPMediaItemPropertyArtist:@"Fixture"};
        assert(MBIdentifyItem(exact, song) == MBMatchingItem);
    }
    return 0;
}
