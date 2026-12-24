/*
 * DebugTV's video test: the films of make-clips.sh through VideoToolbox, as fast as they go, and every frame compared with
 * what ffmpeg makes of it (NAME.crc). H.264 and HEVC say what comes out to the last bit, so any difference is an error.
 */
#import "video.h"
#import "pages.h"
#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>
#import <arm_acle.h>
#import <mach/mach_time.h>
#import <stdatomic.h>
#import <sys/resource.h>

struct result {
	int64_t pts;
	uint32_t crc;
};

@interface VideoRun : NSObject
@property (nonatomic) NSLock *lock;
@property (nonatomic) NSMutableData *results;           /* struct result */
@property (nonatomic) BOOL check;
@property (nonatomic) long frames, failed;
@property (nonatomic) OSStatus error;
@property (nonatomic) OSType pixels;
@end
@implementation VideoRun
@end

/* zlib's CRC-32, with the processor's own instruction (the Pi 4 has it; it lacks the one libz would use) */
static uint32_t
crc_bytes(uint32_t crc, const uint8_t *p, size_t n)
{
	for (; n >= 8; n -= 8, p += 8) {
		uint64_t v;
		memcpy(&v, p, 8);
		crc = __crc32d(crc, v);
	}
	while (n--) {
		crc = __crc32b(crc, *p++);
	}
	return crc;
}

static uint32_t
frame_crc(CVPixelBufferRef b)
{
	uint32_t crc = ~0u;
	OSType f = CVPixelBufferGetPixelFormatType(b);
	size_t sample = f == kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange || f == kCVPixelFormatType_420YpCbCr10BiPlanarFullRange ? 2 : 1;

	CVPixelBufferLockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
	for (size_t plane = 0; plane < CVPixelBufferGetPlaneCount(b); plane++) {
		const uint8_t *row = CVPixelBufferGetBaseAddressOfPlane(b, plane);
		size_t width = CVPixelBufferGetWidthOfPlane(b, plane) * (plane ? 2 : 1) * sample;

		for (size_t y = 0; y < CVPixelBufferGetHeightOfPlane(b, plane); y++) {
			crc = crc_bytes(crc, row, width);
			row += CVPixelBufferGetBytesPerRowOfPlane(b, plane);
		}
	}
	CVPixelBufferUnlockBaseAddress(b, kCVPixelBufferLock_ReadOnly);
	return ~crc;
}

static void
decoded(void *ref, void *frame, OSStatus e, VTDecodeInfoFlags flags, CVImageBufferRef image, CMTime pts, CMTime duration)
{
	VideoRun *run = (__bridge VideoRun *)ref;
	(void)frame; (void)flags; (void)duration;
	struct result r = { CMTimeConvertScale(pts, 90000, kCMTimeRoundingMethod_Default).value, 0 };

	if (image && run.check) {
		r.crc = frame_crc(image);
	}
	[run.lock lock];
	run.frames++;
	if (image) {
		run.pixels = CVPixelBufferGetPixelFormatType(image);
		[run.results appendBytes:&r length:sizeof(r)];
	} else {
		run.failed++;
		run.error = e;
	}
	[run.lock unlock];
}

static double
cpu_seconds(void)
{
	struct rusage u;
	getrusage(RUSAGE_SELF, &u);
	return (double)(u.ru_utime.tv_sec + u.ru_stime.tv_sec) + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

static NSString *
four(OSType t)
{
	return [NSString stringWithFormat:@"%c%c%c%c", t >> 24, t >> 16 & 255, t >> 8 & 255, t & 255];
}

/* One way through the film; the seconds it took, or the error */
static OSStatus
decode(NSArray *samples, BOOL ten, VideoRun *run, double *took, NSString **who)
{
	CMFormatDescriptionRef format = CMSampleBufferGetFormatDescription((__bridge CMSampleBufferRef)samples[0]);
	NSDictionary *attributes = @{
		(id)kCVPixelBufferPixelFormatTypeKey: @(ten ? kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
		(id)kCVPixelBufferIOSurfacePropertiesKey: @{},
	};
	VTDecompressionOutputCallbackRecord cb = { decoded, (__bridge void *)run };
	VTDecompressionSessionRef s = NULL;
	OSStatus e = VTDecompressionSessionCreate(NULL, format, NULL, (__bridge CFDictionaryRef)attributes, &cb, &s);

	if (e != noErr) {
		return e;
	}
	CFTypeRef hw = NULL;
	VTSessionCopyProperty(s, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, NULL, &hw);
	*who = hw == kCFBooleanTrue ? @"hardware" : @"software";
	if (hw) {
		CFRelease(hw);
	}
	double start = CACurrentMediaTime();
	for (id sample in samples) {
		e = VTDecompressionSessionDecodeFrame(s, (__bridge CMSampleBufferRef)sample, kVTDecodeFrame_EnableAsynchronousDecompression, NULL, NULL);
		if (e != noErr) {
			break;
		}
	}
	VTDecompressionSessionWaitForAsynchronousFrames(s);
	*took = CACurrentMediaTime() - start;
	VTDecompressionSessionInvalidate(s);
	CFRelease(s);
	return e;
}

static NSString *
test_film(NSURL *url)
{
	AVURLAsset *asset = [AVURLAsset URLAssetWithURL:url options:nil];
	dispatch_semaphore_t loaded = dispatch_semaphore_create(0);
	__block AVAssetTrack *track;
	__block NSError *error;
	[asset loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *e) {
		track = tracks.firstObject;
		error = e;
		dispatch_semaphore_signal(loaded);
	}];
	dispatch_semaphore_wait(loaded, DISPATCH_TIME_FOREVER);
	AVAssetReader *reader = track ? [AVAssetReader assetReaderWithAsset:asset error:&error] : nil;
	if (!reader) {
		return [NSString stringWithFormat:@"cannot be read: %@", error.localizedDescription];
	}
	AVAssetReaderTrackOutput *out = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:nil];
	[reader addOutput:out];
	[reader startReading];
	NSMutableArray *samples = [NSMutableArray array];
	for (CMSampleBufferRef b; (b = [out copyNextSampleBuffer]);) {
		if (CMSampleBufferGetNumSamples(b) > 0) {
			[samples addObject:(__bridge id)b];
		}
		CFRelease(b);
	}
	if (samples.count == 0) {
		return [NSString stringWithFormat:@"no frames: %@", reader.error.localizedDescription];
	}

	NSString *who = @"?";
	double took = 0, ignored = 0;
	BOOL ten = [url.URLByDeletingPathExtension.lastPathComponent hasSuffix:@"-10"];
	VideoRun *fast = [VideoRun new], *check = [VideoRun new];
	fast.lock = [NSLock new];
	fast.results = [NSMutableData data];
	check.lock = [NSLock new];
	check.results = [NSMutableData data];
	check.check = YES;
	double cpu = cpu_seconds();
	OSStatus e = decode(samples, ten, fast, &took, &who);
	cpu = cpu_seconds() - cpu;
	if (e != noErr) {
		return [NSString stringWithFormat:@"no: error %d after %ld frames (%@)", (int)e, fast.frames, who];
	}
	decode(samples, ten, check, &ignored, &who);

	NSData *want = [NSData dataWithContentsOfURL:[url.URLByDeletingPathExtension URLByAppendingPathExtension:@"crc"]];
	struct result *r = check.results.mutableBytes;
	size_t n = check.results.length / sizeof(*r), wrong = 0, first = 0;
	qsort_b(r, n, sizeof(*r), ^(const void *a, const void *b) {
		int64_t x = ((const struct result *)a)->pts, y = ((const struct result *)b)->pts;
		return x < y ? -1 : x > y;
	});
	for (size_t i = 0; i < n && i < want.length / 4; i++) {
		if (r[i].crc != ((const uint32_t *)want.bytes)[i] && wrong++ == 0) {
			first = i;
		}
	}
	NSString *right = n != want.length / 4 ? [NSString stringWithFormat:@"%zu frames of %lu", n, (unsigned long)want.length / 4] :
	    wrong ? [NSString stringWithFormat:@"%zu of %zu frames WRONG, from %zu", wrong, n, first] : @"every frame right";
	return [NSString stringWithFormat:@"%.1f frames/s, %.0f%% of a processor here, %@, %@, %@%@", fast.frames / took,
	    cpu / took * 100, who, four(fast.pixels), right,
	    fast.failed ? [NSString stringWithFormat:@", %ld failed (%d)", fast.failed, (int)fast.error] : @""];
}

static NSArray<NSURL *> *
bundled_films(void)
{
	return [[NSBundle.mainBundle URLsForResourcesWithExtension:@"mp4" subdirectory:@"clips"]
	    sortedArrayUsingComparator:^(NSURL *a, NSURL *b) { return [a.lastPathComponent compare:b.lastPathComponent]; }];
}

static NSMutableString *report;

NSString *
video_test_text(void)
{
	@synchronized (VideoRun.class) {
		return report ? [report copy] : @"";
	}
}

void
video_test(void)
{
	static atomic_bool busy;
	if (atomic_exchange(&busy, true)) {
		return;
	}
	@synchronized (VideoRun.class) {
		report = [NSMutableString stringWithString:@"\nDecoding the test films as fast as possible:\n"];
	}
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		NSArray *films = bundled_films();
		if (films.count == 0) {
			@synchronized (VideoRun.class) {
				[report appendString:@"none in this build\n"];
			}
		}
		for (NSURL *url in films) {
			@autoreleasepool {
				NSString *name = url.lastPathComponent.stringByDeletingPathExtension, *say;
				@try {
					say = test_film(url);
				} @catch (NSException *x) {
					say = [NSString stringWithFormat:@"%@: %@", x.name, x.reason];
				}
				NSLog(@"DebugTV: video: %@: %@", name, say);
				@synchronized (VideoRun.class) {
					[report appendFormat:@"%@\n   %@\n", name, say];
				}
			}
		}
		NSLog(@"DebugTV: video: done");
		atomic_store(&busy, false);
	});
}

#pragma mark On the screen

static NSMutableString *played;

@interface FilmView : UIView
@end
@implementation FilmView
+ (Class)layerClass { return [AVPlayerLayer class]; }
@end

@interface FilmController : DebugTestController
@property (nonatomic) NSArray<NSURL *> *films;
@property (nonatomic) NSUInteger at;
@property (nonatomic) AVPlayer *player;
@property (nonatomic) FilmView *film;
@property (nonatomic) UILabel *caption;
@property (nonatomic) NSTimer *timer;
@property (nonatomic) double began, first, moved;
@property (nonatomic) CMTime last;
@end

@implementation FilmController

- (void)viewDidLoad
{
	[super viewDidLoad];
	NSString *other = NSProcessInfo.processInfo.environment[@"DEBUG_FILMS"];
	if (other.length) {
		NSMutableArray *urls = [NSMutableArray array];
		for (NSString *u in [other componentsSeparatedByString:@" "]) {
			[urls addObject:[NSURL URLWithString:u]];
		}
		self.films = urls;
	} else {
		self.films = bundled_films();
	}
	self.film = [[FilmView alloc] initWithFrame:self.view.bounds];
	[self.view addSubview:self.film];
	self.caption = [[UILabel alloc] initWithFrame:CGRectMake(60, 30, 1800, 50)];
	self.caption.font = [UIFont monospacedDigitSystemFontOfSize:32 weight:UIFontWeightBold];
	self.caption.textColor = UIColor.whiteColor;
	[self.view addSubview:self.caption];
	@synchronized (VideoRun.class) {
		played = [NSMutableString string];
	}
	[self next];
}

- (void)next
{
	[self.timer invalidate];
	if (self.at >= self.films.count) {
		NSLog(@"DebugTV: film: done");
		[self dismissViewControllerAnimated:NO completion:nil];
		return;
	}
	NSURL *url = self.films[self.at];
	self.caption.text = url.lastPathComponent;
	self.player = [AVPlayer playerWithURL:url];
	((AVPlayerLayer *)self.film.layer).player = self.player;
	self.began = CACurrentMediaTime();
	self.first = 0;
	self.moved = self.began;
	self.last = kCMTimeZero;
	__weak FilmController *me = self;
	self.timer = [NSTimer scheduledTimerWithTimeInterval:0.1 repeats:YES block:^(NSTimer *t) { (void)t; [me look]; }];
	[self.player play];
}

- (void)look
{
	AVPlayerItem *item = self.player.currentItem;
	double now = CACurrentMediaTime(), at = CMTimeGetSeconds(item.currentTime), length = CMTimeGetSeconds(item.duration);

	if (CMTimeCompare(item.currentTime, self.last) != 0) {
		self.last = item.currentTime;
		self.moved = now;
		if (self.first == 0) {
			self.first = now;
		}
	}
	BOOL ended = isfinite(length) && length > 0 && at >= length - 0.05;
	if (!ended && item.status != AVPlayerItemStatusFailed && now - self.moved < 30) {
		return;
	}
	long dropped = 0;
	for (AVPlayerItemAccessLogEvent *e in item.accessLog.events) {
		dropped += e.numberOfDroppedVideoFrames;
	}
	double rate = 0;
	for (AVPlayerItemTrack *t in item.tracks) {
		rate = MAX(rate, t.currentVideoFrameRate);
	}
	NSString *say = [NSString stringWithFormat:@"%@: %@, %.0fx%.0f, began after %.1f s, %.1f s of film in %.1f s, %ld frames dropped, %.1f frames/s last%@",
	    self.films[self.at].lastPathComponent, item.status == AVPlayerItemStatusFailed ? @"FAILED" : ended ? @"played" : @"STUCK",
	    item.presentationSize.width, item.presentationSize.height, self.first - self.began, at, now - self.first, dropped, rate,
	    item.error ? [NSString stringWithFormat:@", %@", item.error] : @""];
	NSLog(@"DebugTV: film: %@", say);
	@synchronized (VideoRun.class) {
		[played appendFormat:@"%@\n", say];
	}
	self.at++;
	[self next];
}

- (void)viewDidDisappear:(BOOL)animated
{
	[super viewDidDisappear:animated];
	[self.timer invalidate];
	[self.player pause];
	self.player = nil;
}

@end

void
films_play(UIViewController *from)
{
	FilmController *c = [FilmController new];
	c.modalPresentationStyle = UIModalPresentationFullScreen;
	[from presentViewController:c animated:NO completion:nil];
}

NSString *
films_text(void)
{
	@synchronized (VideoRun.class) {
		return played.length ? [played copy] : @"Plays each test film once on the whole screen.\nMenu twice within a second leaves.";
	}
}
