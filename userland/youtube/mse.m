/*
 * See mse.h. A session is one MediaSource on one <video>; it has a track for each SourceBuffer. A track keeps the samples
 * the page has appended, in decoding order, and hands them to a renderer of AVFoundation's (a display layer's, or the
 * audio renderer), both on one AVSampleBufferRenderSynchronizer, whose clock is the film's time.
 *
 * Everything of a session happens on its queue `q`; only WebKit and the layer's place are the main thread's.
 */
#import "mse.h"
#import "fmp4.h"
#import <AVFoundation/AVFoundation.h>
#import <AudioToolbox/AudioToolbox.h>
#import <TargetConditionals.h>
#import <CoreImage/CoreImage.h>
#import <objc/message.h>
#if !TARGET_OS_OSX
#import <UIKit/UIKit.h>
#endif

#define GAP             0.3     /* seconds between two samples that are no hole */
#define START_AHEAD     1.0     /* seconds that must be there before it plays (again) */
#define MOST_BYTES      (96u << 20)

@interface NSObject (TubeWebKit)
- (id)userContentController;
- (void)addUserScript:(id)script;
- (void)addScriptMessageHandlerWithReply:(id)handler contentWorld:(id)world name:(NSString *)name;
+ (id)pageWorld;
- (void)evaluateJavaScript:(NSString *)js completionHandler:(void (^)(id, NSError *))done;
@end

struct sample {
	double pts, dts, duration;
	CFTypeRef data;                 /* the NSData its bytes are in (one reference each) */
	CFTypeRef format;               /* CMFormatDescription, the same */
	uint32_t offset, size;
	uint32_t run, seq;              /* samples that belong together: the seq-th of a run needs the ones before, from a sync on */
	bool sync;
};

/* ---- a SourceBuffer ---- */

@interface TubeTrack : NSObject {
@public
	struct fmp4 parser;
	struct sample *list;
	unsigned count, room;
	size_t bytes;
	uint32_t run, seq;              /* the run being appended */
	double run_end;                 /* the decoding time after its last sample */
	bool need_sync;
	CMFormatDescriptionRef format;
	double offset, window_start, window_end;
	/* what went to the renderer */
	uint32_t fed_run, fed_seq;
	bool fed_any;
	double fed_until;
	double show_from;               /* what is shown before it was already, or is not wanted: decoded only */
	bool asking;
	unsigned long fed;
}
@property (nonatomic) BOOL video, described;
@property (nonatomic) id<AVQueuedSampleBufferRendering> renderer;
@property (nonatomic) uint32_t width, height;
@property (nonatomic) double duration;
@property (nonatomic) NSString *error;
@end

static void
free_block(void *data, void *memory, size_t size)
{
	(void)memory; (void)size;
	CFRelease(data);
}

@implementation TubeTrack

static void track_told(void *c, const struct fmp4_track *t) { [(__bridge TubeTrack *)c described:t]; }
static void samples_told(void *c, const struct fmp4_sample *s, unsigned n, const uint8_t *b) { [(__bridge TubeTrack *)c samples:s count:n bytes:b]; }

- (instancetype)init
{
	if ((self = [super init])) {
		parser = (struct fmp4){ .context = (__bridge void *)self, .track = track_told, .samples = samples_told };
		window_end = INFINITY;
		run = 1;
		need_sync = true;
	}
	return self;
}

- (void)dealloc
{
	[self drop:0 to:count];
	free(list);
	fmp4_free(&parser);
	if (format) {
		CFRelease(format);
	}
}

- (void)described:(const struct fmp4_track *)t
{
	CMFormatDescriptionRef f = NULL;
	OSStatus err = -1;

	if (t->video) {
		NSString *atom = t->config_type == FMP4_TYPE('a', 'v', 'c', 'C') ? @"avcC" : @"hvcC";
		NSDictionary *more = @{ (__bridge id)kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms:
		    @{ atom: [NSData dataWithBytes:t->config length:t->config_size] } };
		CMVideoCodecType type = t->config_type == FMP4_TYPE('a', 'v', 'c', 'C') ? kCMVideoCodecType_H264 : kCMVideoCodecType_HEVC;

		err = CMVideoFormatDescriptionCreate(NULL, type, (int32_t)t->width, (int32_t)t->height, (__bridge CFDictionaryRef)more, &f);
	} else {
		AudioStreamBasicDescription d = { .mFormatID = kAudioFormatMPEG4AAC };
		UInt32 size = sizeof(d);

		if (AudioFormatGetProperty(kAudioFormatProperty_FormatInfo, t->config_size, t->config, &size, &d) != 0 || d.mSampleRate == 0) {
			d.mSampleRate = t->rate;
			d.mChannelsPerFrame = t->channels;
			d.mFramesPerPacket = 1024;
		}
		err = CMAudioFormatDescriptionCreate(NULL, &d, 0, NULL, t->config_size, t->config, NULL, &f);
	}
	if (err != 0) {
		self.error = [NSString stringWithFormat:@"the description of the %s is not understood (%d)", t->video ? "film" : "sound", (int)err];
		return;
	}
	if (format) {
		CFRelease(format);
	}
	format = f;
	self.video = t->video;
	self.width = t->width;
	self.height = t->height;
	self.duration = t->duration;
	self.described = YES;
	[self newRun];
}

- (void)newRun
{
	run++;
	seq = 0;
	need_sync = true;
}

- (void)drop:(unsigned)from to:(unsigned)to
{
	for (unsigned i = from; i < to; i++) {
		bytes -= list[i].size;
		CFRelease(list[i].data);
		CFRelease(list[i].format);
	}
	if (to > from) {
		memmove(&list[from], &list[to], (count - to) * sizeof(list[0]));
		count -= to - from;
	}
}

/* Those shown in [from, to) go, and what can't be decoded without them; but not those of run `keep`. */
- (void)cut:(double)from to:(double)to keep:(uint32_t)keep
{
	uint32_t broken = 0;            /* the run that has lost one, up to its next sync */

	for (unsigned i = 0; i < count;) {
		struct sample *s = &list[i];
		unsigned n = i;

		while (n < count) {
			s = &list[n];
			if (s->run == keep) {
				break;
			}
			if (s->sync || s->run != broken) {
				broken = 0;
			}
			if (s->pts >= from - 1e-4 && s->pts < to - 1e-4) {
				broken = self.video ? s->run : 0;
			} else if (broken == 0) {
				break;
			}
			n++;
		}
		if (n > i) {
			[self drop:i to:n];
		} else {
			i++;
		}
	}
}

- (void)samples:(const struct fmp4_sample *)s count:(unsigned)n bytes:(const uint8_t *)b
{
	struct sample *new = calloc(n, sizeof(new[0]));
	unsigned have = 0;
	size_t all = 0;
	double first = INFINITY, end = -INFINITY;
	NSData *data;

	for (unsigned i = 0; i < n; i++) {
		all += s[i].size;
	}
	data = [NSData dataWithBytes:b length:all];
	all = 0;
	for (unsigned i = 0; i < n; i++) {
		double pts = s[i].pts + offset, dts = s[i].dts + offset, length = s[i].duration > 0 ? s[i].duration : 0.001;
		uint32_t where = (uint32_t)all;

		all += s[i].size;
		if (seq != 0 && (dts < run_end - 0.05 || dts > run_end + (self.video ? 1 : 0.1))) {
			if (have) {
				/* (within one append: what came before the jump first) */
				[self put:new count:have from:first to:end];
				have = 0;
				first = INFINITY;
				end = -INFINITY;
			}
			[self newRun];
		}
		if (pts < window_start - 1e-4 || pts + length > window_end + 1e-4) {
			need_sync = true;
			continue;
		}
		if (need_sync && !s[i].sync) {
			continue;
		}
		if (need_sync && seq != 0) {
			[self newRun];
		}
		need_sync = false;
		new[have++] = (struct sample){ .pts = pts, .dts = dts, .duration = length, .data = CFBridgingRetain(data),
		    .format = CFRetain(format), .offset = where, .size = s[i].size, .run = run, .seq = seq++, .sync = s[i].sync };
		run_end = dts + length;
		first = MIN(first, pts);
		end = MAX(end, pts + length);
	}
	if (have) {
		[self put:new count:have from:first to:end];
	}
	free(new);
}

- (void)put:(struct sample *)new count:(unsigned)n from:(double)first to:(double)end
{
	unsigned at = count;

	[self cut:first to:end keep:new[0].run];
	/* after the run's own, or after all that is shown before it */
	while (at != 0 && list[at - 1].run != new[0].run && list[at - 1].pts >= first) {
		at--;
	}
	if (new[0].seq != 0) {
		for (unsigned i = count; i-- != 0;) {
			if (list[i].run == new[0].run) {
				at = i + 1;
				break;
			}
		}
	}
	if (count + n > room) {
		room = (count + n) * 2;
		list = realloc(list, room * sizeof(list[0]));
	}
	memmove(&list[at + n], &list[at], (count - at) * sizeof(list[0]));
	memcpy(&list[at], new, n * sizeof(list[0]));
	count += n;
	for (unsigned i = 0; i < n; i++) {
		bytes += new[i].size;
	}
}

/* [[start, end], ...] */
- (NSArray *)buffered
{
	NSMutableArray *all = [NSMutableArray array];
	double from = 0, to = 0, gap = self.video ? 0.25 : 0.1;
	bool any = false;

	for (unsigned i = 0; i < count; i++) {
		struct sample *s = &list[i];

		if (any && s->pts <= to + gap && s->pts >= from - gap) {
			from = MIN(from, s->pts);
			to = MAX(to, s->pts + s->duration);
			continue;
		}
		if (any) {
			[all addObject:@[@(from), @(to)]];
		}
		from = s->pts;
		to = s->pts + s->duration;
		any = true;
	}
	if (any) {
		[all addObject:@[@(from), @(to)]];
	}
	return all;
}

/* ---- to the renderer ---- */

/* The next one to go is the one shown at t (again). */
- (void)from:(double)t
{
	fed_any = false;
	fed_until = show_from = t;
}

/* The next sample to decode, or count. A jump (*jump) goes to the sync before what is to be shown next. */
- (unsigned)next:(bool *)jump
{
	unsigned i, sync;

	*jump = false;
	if (fed_any) {
		/* (close to the front, as what has been played is thrown away) */
		for (i = 0; i < count; i++) {
			if (list[i].run == fed_run && list[i].seq == fed_seq + 1) {
				return i;
			}
		}
	}
	for (i = 0; i < count && list[i].pts + list[i].duration <= fed_until + 1e-3; i++) {
	}
	if (i == count || list[i].pts > fed_until + GAP) {
		return count;
	}
	for (sync = i; !list[sync].sync; sync--) {
		if (sync == 0 || list[sync - 1].run != list[sync].run || list[sync - 1].seq + 1 != list[sync].seq) {
			return count;
		}
	}
	*jump = true;
	return sync;
}

static void
attach(CMSampleBufferRef b, CFStringRef key)
{
	CFArrayRef all = CMSampleBufferGetSampleAttachmentsArray(b, true);

	if (all && CFArrayGetCount(all) != 0) {
		CFDictionarySetValue((CFMutableDictionaryRef)CFArrayGetValueAtIndex(all, 0), key, kCFBooleanTrue);
	}
}

static CMSampleBufferRef
make_buffer(const struct sample *s, unsigned n)
{
	const int32_t scale = 705600000;        /* (a whole number for every rate of frames and of sound) */
	CMBlockBufferRef block = NULL;
	CMSampleBufferRef out = NULL;
	NSData *data = (__bridge NSData *)s[0].data;
	CMSampleTimingInfo time = { CMTimeMakeWithSeconds(s[0].duration, scale), CMTimeMakeWithSeconds(s[0].pts, scale),
		CMTimeMakeWithSeconds(s[0].dts, scale) };
	size_t size[16], all = 0;

	for (unsigned i = 0; i < n; i++) {
		size[i] = s[i].size;
		all += s[i].size;
	}
	CMBlockBufferCustomBlockSource source = { .version = kCMBlockBufferCustomBlockSourceVersion, .FreeBlock = free_block,
		.refCon = (void *)CFRetain(s[0].data) };
	if (CMBlockBufferCreateWithMemoryBlock(NULL, (void *)data.bytes, data.length, NULL, &source, s[0].offset, all, 0, &block) != 0) {
		CFRelease(s[0].data);
		return NULL;
	}
	CMSampleBufferCreateReady(NULL, block, (CMFormatDescriptionRef)s[0].format, n, 1, &time, n, size, &out);
	CFRelease(block);
	return out;
}

/* As much as the renderer takes. False: there is no more. */
- (BOOL)feed
{
	while (self.renderer.readyForMoreMediaData) {
		bool jump;
		unsigned i = [self next:&jump], n = 1;

		if (i == count) {
			return NO;
		}
		const struct sample *s = &list[i];
		if (jump) {
			show_from = fed_until;
		}
		if (!self.video) {
			while (n < 10 && i + n < count && s[n].run == s->run && s[n].seq == s->seq + n && s[n].data == s->data &&
			    s[n].format == s->format && s[n].offset == s[n - 1].offset + s[n - 1].size) {
				n++;
			}
		}
		CMSampleBufferRef b = make_buffer(s, n);
		if (b) {
			if (self.video && !s->sync) {
				attach(b, kCMSampleAttachmentKey_NotSync);
			}
			if (self.video && s->pts + s->duration <= show_from + 1e-3) {
				attach(b, kCMSampleAttachmentKey_DoNotDisplay);
			}
			[self.renderer enqueueSampleBuffer:b];
			CFRelease(b);
		}
		fed += n;
		fed_any = true;
		fed_run = s[n - 1].run;
		fed_seq = s[n - 1].seq;
		fed_until = MAX(fed_until, s[n - 1].pts + s[n - 1].duration);
	}
	return YES;
}

/* The end of what is there without a hole from t on; t itself if nothing is. */
- (double)endFrom:(double)t
{
	for (NSArray<NSNumber *> *r in [self buffered]) {
		if (r[0].doubleValue <= t + GAP && r[1].doubleValue > t) {
			return r[1].doubleValue;
		}
	}
	return t;
}
@end

/* ---- a MediaSource on a <video> ---- */

@interface TubeSession : NSObject {
@public
	dispatch_queue_t q;
	NSMutableDictionary<NSNumber *, TubeTrack *> *tracks;
	bool wants, going, eos, ended, seeking, closed, told_going;
	double at, rate, length, told_at, metrics_at, logged_at;
	unsigned long frames, dropped;
}
@property (nonatomic) NSNumber *name;
@property (nonatomic) AVSampleBufferRenderSynchronizer *sync;
@property (nonatomic) AVSampleBufferDisplayLayer *layer;
@property (nonatomic) AVSampleBufferAudioRenderer *audio;
@property (nonatomic) dispatch_source_t timer;
@property (nonatomic, copy) void (^tell)(NSDictionary *);
@end

@implementation TubeSession

- (instancetype)initWithName:(NSNumber *)name
{
	if ((self = [super init])) {
		self.name = name;
		q = dispatch_queue_create("TubeMedia", DISPATCH_QUEUE_SERIAL);
		tracks = [NSMutableDictionary dictionary];
		rate = 1;
		self.sync = [AVSampleBufferRenderSynchronizer new];
		self.sync.delaysRateChangeUntilHasSufficientMediaData = NO;
		self.layer = [AVSampleBufferDisplayLayer new];
		self.layer.videoGravity = AVLayerVideoGravityResizeAspect;
		self.layer.actions = @{ @"bounds": NSNull.null, @"position": NSNull.null };
		self.timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
		dispatch_source_set_timer(self.timer, dispatch_time(0, 100 * NSEC_PER_MSEC), 100 * NSEC_PER_MSEC, 10 * NSEC_PER_MSEC);
		__weak TubeSession *me = self;
		dispatch_source_set_event_handler(self.timer, ^{ [me tick]; });
		dispatch_resume(self.timer);
	}
	return self;
}

- (void)close
{
	dispatch_source_cancel(self.timer);
	[self.layer removeFromSuperlayer];
	dispatch_async(q, ^{
		self->closed = true;
		[self.sync setRate:0 time:kCMTimeInvalid];
		for (TubeTrack *t in self->tracks.allValues) {
			[t.renderer stopRequestingMediaData];
			[t.renderer flush];
		}
		[self->tracks removeAllObjects];
	});
}

- (double)now
{
	double t = going ? CMTimeGetSeconds(CMTimebaseGetTime(self.sync.timebase)) : at;

	return isfinite(t) ? t : at;
}

- (void)run:(bool)on
{
	at = [self now];
	going = on;
	[self.sync setRate:on ? (float)rate : 0 time:CMTimeMakeWithSeconds(at, 705600000)];
}

- (void)ask:(TubeTrack *)t
{
	if (!t.renderer || t->asking || seeking) {
		return;
	}
	t->asking = true;
	__weak TubeSession *me = self;
	__weak TubeTrack *track = t;
	[t.renderer requestMediaDataWhenReadyOnQueue:q usingBlock:^{
		TubeTrack *k = track;
		TubeSession *s = me;
		if (k && (!s || s->closed || ![k feed])) {
			/* (it would be called again and again: asked anew when something is appended) */
			[k.renderer stopRequestingMediaData];
			k->asking = false;
		}
	}];
}

/* how far the film is there from t on, in all its tracks */
- (double)endFrom:(double)t
{
	double end = INFINITY;

	for (TubeTrack *k in tracks.allValues) {
		double e = [k endFrom:t];
		/* at the very end one track may be a little shorter */
		if (eos && e == t && k->count != 0 && t > [[[k buffered] lastObject][0] doubleValue]) {
			continue;
		}
		end = MIN(end, e);
	}
	return isfinite(end) ? end : t;
}

- (double)last
{
	double last = 0;

	for (TubeTrack *k in tracks.allValues) {
		last = MAX(last, [[[k buffered] lastObject][1] doubleValue]);
	}
	return last;
}

- (void)refeed
{
	for (TubeTrack *t in tracks.allValues) {
		if (t->asking) {
			[t.renderer stopRequestingMediaData];
			t->asking = false;
		}
		[t.renderer flush];
		[t from:at];
		[self ask:t];
	}
}

- (void)seek:(double)t
{
	[self run:false];
	at = t;
	[self.sync setRate:0 time:CMTimeMakeWithSeconds(t, 705600000)];
	seeking = true;
	ended = false;
	[self tick];
}

- (void)tick
{
	double t = [self now], end, last;

	if (closed || tracks.count == 0) {
		return;
	}
	for (TubeTrack *k in tracks.allValues) {
		/* (the protocol of the two renderers does not have these) */
		AVSampleBufferVideoRenderer *v = k.video ? (id)k.renderer : nil;
		AVSampleBufferAudioRenderer *a = k.video ? nil : (id)k.renderer;
		if (v.requiresFlushToResumeDecoding || (v ? v.status : a.status) == AVQueuedSampleBufferRenderingStatusFailed) {
			NSLog(@"TubeTV: the %s stopped (%@): again from %.1f s", v ? "picture" : "sound", (v ? v.error : a.error).localizedDescription, t);
			[self run:false];
			[self refeed];
			break;
		}
	}
	end = [self endFrom:t];
	last = [self last];
	if (seeking && (end > t || (eos && t >= last - GAP))) {
		seeking = false;
		[self refeed];
		self.tell(@{ @"seeked": @YES, @"t": @(t) });
	}
	if (going && eos && t >= last - 0.02) {
		[self run:false];
		at = MAX(last, length);
		ended = true;
	} else if (going && !eos && end - t < 0.05) {
		[self run:false];
	} else if (wants && !going && !seeking && !ended && ((eos && end > t) || end - t >= START_AHEAD)) {
		[self run:true];
	}
	t = [self now];
	if (going && fabs(t - metrics_at) >= 1) {
		metrics_at = t;
		__weak TubeSession *me = self;
		[self.layer.sampleBufferRenderer loadVideoPerformanceMetricsWithCompletionHandler:^(AVVideoPerformanceMetrics *m) {
			TubeSession *s = me;
			if (s && m) {
				dispatch_async(s->q, ^{
					s->frames = (unsigned long)m.totalNumberOfFrames;
					s->dropped = (unsigned long)m.numberOfDroppedFrames;
					if (fabs(t - s->logged_at) >= 10) {
						s->logged_at = t;
						NSLog(@"TubeTV: at %.0f s: %lu frames, %lu of them dropped, %.1f MB kept", t, s->frames, s->dropped,
						    (double)[s bytes] / 1e6);
					}
				});
			}
		}];
	}
	/* it goes when the clock moves: the sound's device may take a second to start */
	bool moves = going && (told_going || t > at + 0.005);
	if (moves != told_going || ended || (moves && fabs(t - told_at) >= 0.25)) {
		if (!ended || told_going) {
			self.tell(@{ @"t": @(t), @"going": @(moves), @"ended": @(ended), @"frames": @(frames), @"dropped": @(dropped) });
		}
		told_going = moves;
		told_at = t;
	}
}

- (size_t)bytes
{
	size_t n = 0;

	for (TubeTrack *t in tracks.allValues) {
		n += t->bytes;
	}
	return n;
}

- (NSDictionary *)state:(TubeTrack *)t
{
	if (t.error || t->parser.error) {
		return @{ @"error": t.error ?: @(t->parser.error) };
	}
	return @{ @"buffered": [t buffered], @"bytes": @([self bytes]), @"ready": @(t.described), @"w": @(t.width), @"h": @(t.height),
	    @"duration": @(t.duration) };
}

/* on the queue; the answer for the page */
- (NSDictionary *)does:(NSString *)op with:(NSDictionary *)m
{
	TubeTrack *t = m[@"sb"] ? tracks[m[@"sb"]] : nil;
	double (^number)(NSString *) = ^(NSString *k) { return [m[k] doubleValue]; };

	if ([op isEqual:@"add"]) {
		t = [TubeTrack new];
		t.video = [m[@"type"] hasPrefix:@"video/"];
		if (t.video) {
			t.renderer = self.layer.sampleBufferRenderer;
		} else {
			t.renderer = self.audio = [AVSampleBufferAudioRenderer new];
			self.audio.audioTimePitchAlgorithm = AVAudioTimePitchAlgorithmTimeDomain;
			self.audio.volume = m[@"volume"] ? (float)number(@"volume") : 1;
			self.audio.muted = [m[@"muted"] boolValue];
		}
		tracks[m[@"sb"]] = t;
		[t from:[self now]];
		[self.sync addRenderer:t.renderer];
	} else if ([op isEqual:@"append"] && t) {
		NSData *data = [[NSData alloc] initWithBase64EncodedString:m[@"data"] options:0];
		double now = [self now];

		if (!data) {
			return @{ @"error": @"no data" };
		}
		t->offset = number(@"offset");
		t->window_start = number(@"from");
		t->window_end = m[@"to"] == NSNull.null || !m[@"to"] ? INFINITY : number(@"to");
		(void)fmp4_append(&t->parser, data.bytes, data.length);
		if ([self bytes] > MOST_BYTES - (24u << 20)) {
			for (TubeTrack *k in tracks.allValues) {
				[k cut:-INFINITY to:now - 10 keep:0];
			}
		}
		eos = false;
		[self ask:t];
		[self tick];
		return [self state:t];
	} else if ([op isEqual:@"abort"] && t) {
		fmp4_reset(&t->parser);
		[t newRun];
		return [self state:t];
	} else if ([op isEqual:@"cut"] && t) {
		[t cut:number(@"from") to:m[@"to"] == NSNull.null ? INFINITY : number(@"to") keep:0];
		return [self state:t];
	} else if ([op isEqual:@"drop"] && t) {
		[t.renderer stopRequestingMediaData];
		[t.renderer flush];
		[self.sync removeRenderer:t.renderer atTime:kCMTimeInvalid completionHandler:nil];
		[tracks removeObjectForKey:m[@"sb"]];
	} else if ([op isEqual:@"eos"]) {
		eos = [m[@"on"] boolValue];
		length = number(@"length");
		[self tick];
	} else if ([op isEqual:@"play"]) {
		wants = true;
		[self tick];
	} else if ([op isEqual:@"pause"]) {
		wants = false;
		if (going) {
			[self run:false];
		}
		[self tick];
	} else if ([op isEqual:@"seek"]) {
		[self seek:number(@"t")];
	} else if ([op isEqual:@"rate"]) {
		rate = number(@"rate") > 0 ? number(@"rate") : 1;
		if (going) {
			[self run:true];
		}
	} else if ([op isEqual:@"volume"]) {
		self.audio.volume = (float)number(@"volume");
		self.audio.muted = [m[@"muted"] boolValue];
	}
	return @{ @"t": @([self now]) };
}
@end

/* ---- the page's side ---- */

@implementation TubeMedia {
	CALayer *_parent;
	NSString *_script;
	NSMutableDictionary<NSNumber *, TubeSession *> *_sessions;
	CGRect _frame;
}

- (instancetype)initWithParent:(CALayer *)parent script:(NSString *)script
{
	if ((self = [super init])) {
		_parent = parent;
		_script = script;
		_sessions = [NSMutableDictionary dictionary];
	}
	return self;
}

- (void)install:(id)configuration
{
	NSInteger fps = getenv("TUBE_MAX_FPS") ? atoi(getenv("TUBE_MAX_FPS")) : 30;
	NSInteger height = getenv("TUBE_MAX_HEIGHT") ? atoi(getenv("TUBE_MAX_HEIGHT")) : 720;
	NSString *source = [NSString stringWithFormat:@"try { (() => { const limits = { height: %ld, fps: %ld, bytes: %u };\n%@\n})(); } "
	    "catch (e) { webkit.messageHandlers.tube.postMessage('mse: ' + e + ' line ' + e.line); }",
	    (long)height, (long)fps, MOST_BYTES, _script];
	id script = [NSClassFromString(@"WKUserScript") alloc];
	id controller = [configuration userContentController];

	script = ((id (*)(id, SEL, NSString *, NSInteger, BOOL))objc_msgSend)(script,
	    NSSelectorFromString(@"initWithSource:injectionTime:forMainFrameOnly:"), source, 0, YES);
	[controller addUserScript:script];
	[controller addScriptMessageHandlerWithReply:self contentWorld:[NSClassFromString(@"WKContentWorld") pageWorld] name:@"mse"];
#if !TARGET_OS_OSX
	[AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryPlayback mode:AVAudioSessionModeMoviePlayback options:0 error:nil];
#endif
}

- (void)close
{
	for (TubeSession *s in _sessions.allValues) {
		[s close];
	}
	[_sessions removeAllObjects];
}

- (CGRect)frame
{
	return _frame;
}

- (CGImageRef)copyPicture
{
	CGImageRef image = NULL;

	for (TubeSession *s in _sessions.allValues) {
		CVPixelBufferRef p = [s.layer.sampleBufferRenderer copyDisplayedPixelBuffer];
		if (p) {
			CIImage *i = [CIImage imageWithCVPixelBuffer:p];
			CGImageRelease(image);
			image = [[CIContext context] createCGImage:i fromRect:i.extent];
			CVPixelBufferRelease(p);
		}
	}
	return image;
}

- (void)place:(TubeSession *)s at:(NSDictionary *)m
{
	CGSize all = _parent.bounds.size;
	double k = [m[@"vw"] doubleValue] > 0 ? all.width / [m[@"vw"] doubleValue] : 1;
	CGRect r = CGRectMake([m[@"x"] doubleValue] * k, [m[@"y"] doubleValue] * k, [m[@"w"] doubleValue] * k, [m[@"h"] doubleValue] * k);

#if TARGET_OS_OSX
	r.origin.y = all.height - r.origin.y - r.size.height;
#endif
	_frame = r;
	[CATransaction begin];
	CATransaction.disableActions = YES;
	s.layer.frame = r;
	s.layer.hidden = r.size.width < 2 || r.size.height < 2;
	[CATransaction commit];
}

/* WKScriptMessageHandlerWithReply */
- (void)userContentController:(id)controller didReceiveScriptMessage:(id)message replyHandler:(void (^)(id, NSString *))reply
{
	NSDictionary *m = [message valueForKey:@"body"];
	NSNumber *name = m[@"id"];
	NSString *op = m[@"op"];
	TubeSession *s = _sessions[name];

	(void)controller;
	if ([op isEqual:@"start"]) {
		/* a new page: what the last one had is over */
		[self close];
		reply(@{}, nil);
		return;
	}
	if ([op isEqual:@"open"]) {
		s = [[TubeSession alloc] initWithName:name];
		_sessions[name] = s;
		__weak TubeMedia *me = self;
		s.tell = ^(NSDictionary *what) {
			if (![NSJSONSerialization isValidJSONObject:what]) {
				return;         /* (a time that is none) */
			}
			NSString *json = [[NSString alloc] initWithData:[NSJSONSerialization dataWithJSONObject:what options:0 error:nil]
			    encoding:NSUTF8StringEncoding];
			dispatch_async(dispatch_get_main_queue(), ^{
				TubeMedia *media = me;
#if !TARGET_OS_OSX
				if (what[@"going"]) {
					UIApplication.sharedApplication.idleTimerDisabled = [what[@"going"] boolValue];
				}
#endif
				if (media && media->_sessions[name]) {
					[media.web evaluateJavaScript:[NSString stringWithFormat:@"window.__tubeMSE && __tubeMSE(%@, %@)", name, json]
					    completionHandler:nil];
				}
			});
		};
		[_parent insertSublayer:s.layer atIndex:0];
#if !TARGET_OS_OSX
		dispatch_async(dispatch_get_global_queue(0, 0), ^{ [AVAudioSession.sharedInstance setActive:YES error:nil]; });
#endif
		reply(@{}, nil);
		return;
	}
	if (!s) {
		reply(@{ @"error": @"closed" }, nil);
		return;
	}
	if ([op isEqual:@"close"]) {
		[s close];
		[_sessions removeObjectForKey:name];
		reply(@{}, nil);
		return;
	}
	if ([op isEqual:@"rect"]) {
		[self place:s at:m];
		reply(@{}, nil);
		return;
	}
	if (self.silent && ([op isEqual:@"volume"] || [op isEqual:@"add"])) {
		NSMutableDictionary *quiet = [m mutableCopy];
		quiet[@"muted"] = @YES;
		m = quiet;
	}
	dispatch_async(s->q, ^{
		NSDictionary *answer = s->closed ? @{ @"error": @"closed" } : [s does:op with:m];
		dispatch_async(dispatch_get_main_queue(), ^{ reply(answer, nil); });
	});
}
@end
