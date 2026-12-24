/*
 * DebugTV's pages of text: the board's sensors, processors and memory, network, sound, video and web.
 */
#import "pages.h"
#import "video.h"
#import <AVFAudio/AVFAudio.h>
#import <GameController/GameController.h>
#import <Metal/Metal.h>
#import <VideoToolbox/VideoToolbox.h>
#import <arpa/inet.h>
#import <dlfcn.h>
#import <ifaddrs.h>
#import <mach/mach.h>
#import <mach/mach_time.h>
#import <net/if.h>
#import <net/if_dl.h>
#import <netdb.h>
#import <stdatomic.h>
#import <sys/mount.h>
#import <sys/resource.h>
#import <sys/sysctl.h>

@implementation DebugPage
@end

static NSString *
sysctl_string(const char *name)
{
	size_t n = 0;
	if (sysctlbyname(name, NULL, &n, NULL, 0) != 0 || n == 0) {
		return nil;
	}
	NSMutableData *d = [NSMutableData dataWithLength:n + 1];
	return sysctlbyname(name, d.mutableBytes, &n, NULL, 0) == 0 ? @((const char *)d.bytes) : nil;
}

static NSString *
bar(double part)
{
	int n = (int)lround(fmin(fmax(part, 0), 1) * 30);
	return [[@"" stringByPaddingToLength:n withString:@"#" startingAtIndex:0] stringByPaddingToLength:30 withString:@"."
	    startingAtIndex:0];
}

static NSString *
bytes(uint64_t n)
{
	return n >= 1ULL << 30 ? [NSString stringWithFormat:@"%.2f GB", n / 0x1p30] : [NSString stringWithFormat:@"%.1f MB", n / 0x1p20];
}

#pragma mark System

static NSString *
system_text(void)
{
	struct timeval boot = { 0 };
	size_t n = sizeof(boot);
	sysctlbyname("kern.boottime", &boot, &n, NULL, 0);
	long up = time(NULL) - boot.tv_sec;
	double load[3] = { 0 };
	getloadavg(load, 3);
	struct statfs fs = { 0 }, var = { 0 };
	statfs("/", &fs);
	statfs("/private/var", &var);
	__block CGSize px = CGSizeZero;
	__block double scale = 0;
	__block long hz = 0;
	dispatch_sync(dispatch_get_main_queue(), ^{
		UIScreen *screen = ((UIWindowScene *)UIApplication.sharedApplication.connectedScenes.anyObject).screen;
		px = screen.nativeBounds.size;
		scale = screen.nativeScale;
		hz = screen.maximumFramesPerSecond;
	});

	return [NSString stringWithFormat:
	    @"Model      %@ (%@)\nSystem     tvOS %@\nKernel     %@\nUp         %ldh %02ldm %02lds\n"
	    "Load       %.2f %.2f %.2f\n\nRoot       %@ free of %@ (%s, %s)\n/var       %@ free of %@\n\n"
	    "Screen     %.0f x %.0f, scale %.0f, up to %ld Hz\nLocale     %@\nTime       %@\nPID / UID  %d / %d",
	    sysctl_string("hw.machine"), sysctl_string("hw.model"), NSProcessInfo.processInfo.operatingSystemVersionString,
	    [sysctl_string("kern.version") componentsSeparatedByString:@": "].firstObject,
	    up / 3600, up / 60 % 60, up % 60, load[0], load[1], load[2],
	    bytes((uint64_t)fs.f_bavail * fs.f_bsize), bytes((uint64_t)fs.f_blocks * fs.f_bsize), fs.f_fstypename, fs.f_mntfromname,
	    bytes((uint64_t)var.f_bavail * var.f_bsize), bytes((uint64_t)var.f_blocks * var.f_bsize),
	    px.width, px.height, scale, hz,
	    NSLocale.currentLocale.localeIdentifier, NSDate.date, getpid(), getuid()];
}

#pragma mark Sensors

/* kern.tvpi_board (bcm_usb_kbd.h): "name=value ..." of what the Pi's firmware reports, every 10 s */
static NSString *
sensors_text(void)
{
	static double lowest = 1000, highest = -1000;
	static NSMutableArray<NSNumber *> *history;
	static const char *const thermal[] = { "nominal", "fair", "serious", "critical" };
	NSMutableString *s = [NSMutableString string];
	NSMutableDictionary *v = [NSMutableDictionary dictionary];

	for (NSString *pair in [sysctl_string("kern.tvpi_board") componentsSeparatedByString:@" "]) {
		NSArray *kv = [pair componentsSeparatedByString:@"="];
		if (kv.count == 2) {
			v[kv[0]] = kv[1];
		}
	}
	if (v[@"temp_mc"] == nil) {
		[s appendString:sysctl_string("kern.tvpi_board") == nil ? @"This kernel has no kern.tvpi_board: no board sensors.\n" :
		    @"No reading from the board yet: the first comes with the USB driver.\n"];
	} else {
		double c = [v[@"temp_mc"] doubleValue] / 1000;
		unsigned long t = strtoul([v[@"throttled"] UTF8String], NULL, 16);
		@synchronized (DebugPage.class) {
			lowest = fmin(lowest, c);
			highest = fmax(highest, c);
			history = history ?: [NSMutableArray array];
			[history addObject:@(c)];
			if (history.count > 60) {
				[history removeObjectAtIndex:0];
			}
			NSMutableString *line = [NSMutableString string];
			for (NSNumber *h in history) {
				/* 30 to 85 C (where the firmware starts to throttle) in eight steps */
				int k = (int)fmin(fmax((h.doubleValue - 30) / 55 * 7, 0), 7);
				[line appendFormat:@"%C", (unichar)(0x2581 + k)];
			}
			[s appendFormat:@"SoC        %.1f C   lowest %.1f, highest %.1f\n           %@\n           %@  (85 C: throttled)\n\n",
			    c, lowest, highest, bar(c / 85), line];
		}
		[s appendFormat:@"ARM clock  %@ MHz set, %@ measured by the firmware, %@ at most\n           %@ MHz by the cycle counter\n\n",
		    v[@"clock_mhz"], v[@"measured_mhz"], v[@"max_mhz"], v[@"cpu_mhz"]];
		NSArray *flags = @[@"Under-voltage", @"Frequency capped", @"Throttled", @"Soft temperature limit"];
		[s appendFormat:@"%-24s now    since boot\n", "Firmware flags"];
		for (NSUInteger i = 0; i < flags.count; i++) {
			[s appendFormat:@"  %-22s %-6s %s\n", [flags[i] UTF8String], t >> i & 1 ? "YES" : "no", t >> (16 + i) & 1 ? "YES" : "no"];
		}
		[s appendFormat:@"\nCrypto     %@ traps/s for %@ emulated instructions/s\n", v[@"crypto_traps"], v[@"crypto_instrs"]];
	}
	NSInteger state = NSProcessInfo.processInfo.thermalState;
	[s appendFormat:@"\ntvOS says  thermal state %s, low power mode %s", state >= 0 && state < 4 ? thermal[state] : "?",
	    NSProcessInfo.processInfo.lowPowerModeEnabled ? "on" : "off"];
	return s;
}

#pragma mark Processors and memory

static atomic_int stress_threads;

static NSString *
cpu_text(void)
{
	static NSMutableArray<NSArray *> *before;
	static NSMutableDictionary<NSNumber *, NSNumber *> *spent;
	static uint64_t at;
	NSMutableString *s = [NSMutableString string];

	@synchronized (DebugPage.class) {
		natural_t cpus = 0;
		processor_info_array_t info = NULL;
		mach_msg_type_number_t count = 0;
		if (host_processor_info(mach_host_self(), PROCESSOR_CPU_LOAD_INFO, &cpus, &info, &count) == KERN_SUCCESS) {
			NSMutableArray *now = [NSMutableArray array];
			for (natural_t i = 0; i < cpus; i++) {
				unsigned *t = (unsigned *)info + i * CPU_STATE_MAX;
				[now addObject:@[@(t[0]), @(t[1]), @(t[2]), @(t[3])]];
				unsigned d[4], sum = 0;
				for (int k = 0; k < 4; k++) {
					d[k] = t[k] - (i < before.count ? [before[i][k] unsignedIntValue] : 0);
					sum += d[k];
				}
				double busy = sum ? 1 - (double)d[CPU_STATE_IDLE] / sum : 0;
				[s appendFormat:@"CPU %u      %@ %3.0f%%   user %2.0f system %2.0f\n", i, bar(busy), busy * 100,
				    sum ? 100. * (d[CPU_STATE_USER] + d[CPU_STATE_NICE]) / sum : 0, sum ? 100. * d[CPU_STATE_SYSTEM] / sum : 0];
			}
			vm_deallocate(mach_task_self(), (vm_address_t)info, count * sizeof(int));
			before = now;
		}

		vm_statistics64_data_t vm;
		mach_msg_type_number_t n = HOST_VM_INFO64_REV1_COUNT; /* the SDK's is newer than this kernel's */
		if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&vm, &n) == KERN_SUCCESS) {
			uint64_t all = NSProcessInfo.processInfo.physicalMemory, page = vm_kernel_page_size;
			uint64_t used = (uint64_t)(vm.active_count + vm.wire_count + vm.compressor_page_count) * page;
			[s appendFormat:@"\nMemory     %@ %3.0f%% of %@\n", bar((double)used / all), 100. * used / all, bytes(all)];
			[s appendFormat:@"           free %@, active %@, inactive %@\n           wired %@, compressed %@ in %@\n",
			    bytes(vm.free_count * page), bytes(vm.active_count * page), bytes(vm.inactive_count * page),
			    bytes(vm.wire_count * page), bytes(vm.total_uncompressed_pages_in_compressor * page),
			    bytes(vm.compressor_page_count * page)];
		}

		/* libproc: in libSystem, not in the SDK */
		int (*list)(void *, int) = dlsym(RTLD_DEFAULT, "proc_listallpids");
		int (*name)(int, void *, uint32_t) = dlsym(RTLD_DEFAULT, "proc_name");
		int (*usage)(int, int, void *) = dlsym(RTLD_DEFAULT, "proc_pid_rusage");
		if (list && name && usage) {
			int pids[1024], total = list(pids, sizeof(pids)), hidden = 0;
			uint64_t t = mach_absolute_time();
			NSMutableDictionary *now = [NSMutableDictionary dictionary];
			NSMutableArray<NSArray *> *rows = [NSMutableArray array];
			for (int i = 0; i < total; i++) {
				struct rusage_info_v2 r;
				char who[64] = "?";
				if (usage(pids[i], RUSAGE_INFO_V2, &r) != 0) {
					hidden++;
					continue;
				}
				uint64_t cpu = r.ri_user_time + r.ri_system_time;
				now[@(pids[i])] = @(cpu);
				name(pids[i], who, sizeof(who));
				NSNumber *was = spent[@(pids[i])];
				double pct = was && at && t > at ? 100. * (cpu - was.unsignedLongLongValue) / (t - at) : 0;
				[rows addObject:@[@(pct), @(pids[i]), @(who), @(r.ri_phys_footprint)]];
			}
			spent = now;
			at = t;
			[rows sortUsingComparator:^(NSArray *a, NSArray *b) {
				NSComparisonResult c = [b[0] compare:a[0]];
				return c ?: [b[3] compare:a[3]];
			}];
			[s appendFormat:@"\n%d processes%@\n", total, hidden ? [NSString stringWithFormat:@" (%d not ours to look at)", hidden] : @""];
			for (NSArray *r in [rows subarrayWithRange:NSMakeRange(0, MIN(rows.count, 9u))]) {
				[s appendFormat:@"%6d %5.1f%% %10s  %@\n", [r[1] intValue], [r[0] doubleValue], bytes([r[3] unsignedLongLongValue]).UTF8String, r[2]];
			}
		}
	}
	int threads = atomic_load(&stress_threads);
	if (threads) {
		[s appendFormat:@"\nLoad test: %d threads", threads];
	}
	return s;
}

/* keeps every processor busy: watch Sensors meanwhile. Ends by itself after ten minutes. */
static void
stress(void)
{
	static atomic_uint run;
	unsigned mine = atomic_fetch_add(&run, 1) + 1;
	if (atomic_load(&stress_threads)) {
		return;         /* the threads see the new number and end */
	}
	for (NSUInteger i = 0; i < NSProcessInfo.processInfo.activeProcessorCount; i++) {
		atomic_fetch_add(&stress_threads, 1);
		NSThread *t = [[NSThread alloc] initWithBlock:^{
			volatile double x = 1.1;
			time_t end = time(NULL) + 600;
			while (atomic_load(&run) == mine && time(NULL) < end) {
				for (int k = 0; k < 1000000; k++) {
					x = x * 1.0000001 + 0.0000001;
				}
			}
			atomic_fetch_sub(&stress_threads, 1);
		}];
		t.qualityOfService = NSQualityOfServiceUtility; /* the screen still answers */
		[t start];
	}
}

#pragma mark Network

static NSString *net_result = @"";

static NSString *
network_text(void)
{
	NSMutableString *s = [NSMutableString string];
	struct ifaddrs *all = NULL;

	if (getifaddrs(&all) == 0) {
		for (struct ifaddrs *i = all; i; i = i->ifa_next) {
			char a[128] = "";
			if (i->ifa_addr == NULL || (i->ifa_flags & IFF_LOOPBACK)) {
				continue;
			}
			if (i->ifa_addr->sa_family == AF_LINK) {
				struct sockaddr_dl *dl = (void *)i->ifa_addr;
				const struct if_data *d = i->ifa_data;
				const uint8_t *m = (const uint8_t *)LLADDR(dl);
				if (dl->sdl_alen == 6 && d) {
					[s appendFormat:@"%-6s %s  %02x:%02x:%02x:%02x:%02x:%02x  %u Mb/s\n       in  %@, %u errors\n       out %@, %u errors\n",
					    i->ifa_name, i->ifa_flags & IFF_RUNNING ? "running" : "down   ", m[0], m[1], m[2], m[3], m[4], m[5],
					    d->ifi_baudrate / 1000000, bytes(d->ifi_ibytes), d->ifi_ierrors, bytes(d->ifi_obytes), d->ifi_oerrors];
				}
			} else if (getnameinfo(i->ifa_addr, i->ifa_addr->sa_len, a, sizeof(a), NULL, 0, NI_NUMERICHOST) == 0) {
				[s appendFormat:@"%-6s %s\n", i->ifa_name, a];
			}
		}
		freeifaddrs(all);
	}
	if (s.length == 0) {
		[s appendString:@"No interface but the loopback.\n"];
	}
	NSString *lease = sysctl_string("net.tvpi_lease");
	if (lease.length) {
		[s appendFormat:@"\nKernel's lease: %@\n", lease];
	}
	@synchronized (DebugPage.class) {
		[s appendFormat:@"\n%@", net_result];
	}
	return s;
}

static void
net_say(NSString *line, BOOL first)
{
	NSLog(@"DebugTV: net: %@", line);
	@synchronized (DebugPage.class) {
		net_result = first ? [line stringByAppendingString:@"\n"] : [net_result stringByAppendingFormat:@"%@\n", line];
	}
}

static void
net_get(NSString *what, NSString *url)
{
	dispatch_semaphore_t done = dispatch_semaphore_create(0);
	NSURLSessionConfiguration *c = NSURLSessionConfiguration.ephemeralSessionConfiguration;
	c.timeoutIntervalForResource = 30;
	CFTimeInterval start = CACurrentMediaTime();
	NSURLSession *session = [NSURLSession sessionWithConfiguration:c];
	[[session dataTaskWithURL:[NSURL URLWithString:url] completionHandler:^(NSData *data, NSURLResponse *r, NSError *e) {
		double took = CACurrentMediaTime() - start;
		if (e) {
			net_say([NSString stringWithFormat:@"%@: %@", what, e.localizedDescription], NO);
		} else {
			net_say([NSString stringWithFormat:@"%@: HTTP %ld, %@ in %.2f s%@", what, (long)((NSHTTPURLResponse *)r).statusCode,
			    bytes(data.length), took, data.length > 1000000 ? [NSString stringWithFormat:@" (%.1f Mb/s)",
			    data.length * 8 / took / 1e6] : @""], NO);
		}
		dispatch_semaphore_signal(done);
	}] resume];
	dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
	[session finishTasksAndInvalidate];
}

static void
net_test(void)
{
	static atomic_bool busy;
	if (atomic_exchange(&busy, true)) {
		return;
	}
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
		struct addrinfo *a = NULL, hints = { .ai_socktype = SOCK_STREAM };
		CFTimeInterval start = CACurrentMediaTime();
		int e = getaddrinfo("www.apple.com", "443", &hints, &a);
		char host[128] = "";
		if (e == 0) {
			getnameinfo(a->ai_addr, a->ai_addrlen, host, sizeof(host), NULL, 0, NI_NUMERICHOST);
			freeaddrinfo(a);
		}
		net_say([NSString stringWithFormat:@"DNS: %s in %.0f ms", e ? gai_strerror(e) : host, (CACurrentMediaTime() - start) * 1000], YES);
		net_get(@"HTTPS", @"https://www.apple.com/library/test/success.html");
		net_get(@"Download", @"https://speed.cloudflare.com/__down?bytes=10000000");
		atomic_store(&busy, false);
	});
}

#pragma mark Sound

static NSString *sound_result = @"";

static NSString *
sound_text(void)
{
	AVAudioSession *a = AVAudioSession.sharedInstance;
	NSMutableString *s = [NSMutableString string];

	for (AVAudioSessionPortDescription *p in a.currentRoute.outputs) {
		[s appendFormat:@"Output     %@ (%@)\n", p.portName, p.portType];
	}
	if (s.length == 0) {
		[s appendString:@"Output     none\n"];
	}
	@synchronized (DebugPage.class) {
		[s appendFormat:@"Rate       %.0f Hz, %ld channels, volume %.2f, latency %.0f ms\n\n%@", a.sampleRate,
		    (long)a.outputNumberOfChannels, a.outputVolume, a.outputLatency * 1000, sound_result];
	}
	return s;
}

/* 440 Hz for two seconds; says whether anything asked for the samples */
static void
sound_test(void)
{
	static atomic_bool busy;
	if (atomic_exchange(&busy, true)) {
		return;
	}
	dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
		NSString *say;
		__block atomic_long frames = 0;
		NSError *e = nil;
		@try {
			[AVAudioSession.sharedInstance setCategory:AVAudioSessionCategoryPlayback error:&e];
			if (e || ![AVAudioSession.sharedInstance setActive:YES error:&e]) {
				say = [NSString stringWithFormat:@"The audio session: %@", e.localizedDescription];
			} else {
				AVAudioEngine *engine = [AVAudioEngine new];
				AVAudioFormat *f = [[AVAudioFormat alloc] initStandardFormatWithSampleRate:48000 channels:2];
				__block double phase = 0;
				AVAudioSourceNode *tone = [[AVAudioSourceNode alloc] initWithFormat:f renderBlock:^OSStatus(BOOL *silence,
				    const AudioTimeStamp *when, AVAudioFrameCount n, AudioBufferList *out) {
					(void)silence; (void)when;
					for (AVAudioFrameCount i = 0; i < n; i++) {
						float v = 0.2f * (float)sin(phase);
						phase = fmod(phase + 2 * M_PI * 440 / 48000, 2 * M_PI);
						for (UInt32 b = 0; b < out->mNumberBuffers; b++) {
							((float *)out->mBuffers[b].mData)[i] = v;
						}
					}
					atomic_fetch_add(&frames, n);
					return noErr;
				}];
				[engine attachNode:tone];
				[engine connect:tone to:engine.mainMixerNode format:f];
				if (![engine startAndReturnError:&e]) {
					say = [NSString stringWithFormat:@"The audio engine: %@", e.localizedDescription];
				} else {
					sleep(2);
					[engine stop];
					long n = atomic_load(&frames);
					say = [NSString stringWithFormat:@"440 Hz tone: %ld samples were asked for in 2 s (%s)", n,
					    n < 48000 ? "nothing plays them" :
					    AVAudioSession.sharedInstance.currentRoute.outputs.count ? "it plays" : "but there is no output to hear it on"];
				}
			}
		} @catch (NSException *x) {
			say = [NSString stringWithFormat:@"%@: %@", x.name, x.reason];
		}
		NSLog(@"DebugTV: sound: %@", say);
		@synchronized (DebugPage.class) {
			sound_result = say;
		}
		atomic_store(&busy, false);
	});
}

#pragma mark Video and web

static void
no_frame(void *a, void *b, OSStatus c, VTDecodeInfoFlags d, CVImageBufferRef e, CMTime f, CMTime g)
{
	(void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g;
}

static NSString *
decoder(CMVideoFormatDescriptionRef format)
{
	VTDecompressionSessionRef s = NULL;
	VTDecompressionOutputCallbackRecord cb = { no_frame, NULL };
	OSStatus e = VTDecompressionSessionCreate(NULL, format, NULL, NULL, &cb, &s);
	if (e != noErr) {
		return [NSString stringWithFormat:@"no decoder (%d)", (int)e];
	}
	CFTypeRef hw = NULL;
	VTSessionCopyProperty(s, kVTDecompressionPropertyKey_UsingHardwareAcceleratedVideoDecoder, NULL, &hw);
	NSString *r = hw == kCFBooleanTrue ? @"decoder opens (hardware)" : @"decoder opens (software)";
	if (hw) {
		CFRelease(hw);
	}
	VTDecompressionSessionInvalidate(s);
	CFRelease(s);
	return r;
}

static NSString *
video_text(void)
{
	/* once: it doesn't change, and opening decoders isn't free */
	static NSString *text;
	static dispatch_once_t once;
	dispatch_once(&once, ^{
		NSMutableString *s = [NSMutableString string];
		static const uint8_t sps[] = { 0x67, 0x42, 0x00, 0x0a, 0xf8, 0x41, 0xa2 }, pps[] = { 0x68, 0xce, 0x38, 0x80 };
		const uint8_t *sets[] = { sps, pps };
		size_t sizes[] = { sizeof(sps), sizeof(pps) };
		CMVideoFormatDescriptionRef f = NULL;
		OSStatus e = CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, sets, sizes, 4, &f);
		[s appendFormat:@"H.264      %@\n", e ? [NSString stringWithFormat:@"no format (%d)", (int)e] : decoder(f)];
		if (f) {
			CFRelease(f);
		}
		struct { const char *name; CMVideoCodecType type; } codecs[] = {
			{ "HEVC", kCMVideoCodecType_HEVC }, { "VP9", kCMVideoCodecType_VP9 }, { "AV1", kCMVideoCodecType_AV1 },
			{ "JPEG", kCMVideoCodecType_JPEG },
		};
		for (size_t i = 0; i < sizeof(codecs) / sizeof(codecs[0]); i++) {
			[s appendFormat:@"%-10s hardware %s\n", codecs[i].name, VTIsHardwareDecodeSupported(codecs[i].type) ? "yes" : "no"];
		}
		id<MTLDevice> gpu = MTLCreateSystemDefaultDevice();
		[s appendFormat:@"\nMetal      %@\n", gpu ? gpu.name : @"no device"];
		BOOL web = dlopen("/System/Library/Frameworks/WebKit.framework/WebKit", RTLD_NOW) != NULL;
		[s appendFormat:@"WebKit     %@\n", web && NSClassFromString(@"WKWebView") ? [[NSBundle bundleForClass:
		    NSClassFromString(@"WKWebView")] objectForInfoDictionaryKey:@"CFBundleVersion"] : @"missing"];
		text = s;
	});
	return [text stringByAppendingString:video_test_text()];
}

#pragma mark Controllers

static NSString *
controllers_text(void)
{
	__block NSString *r;
	dispatch_sync(dispatch_get_main_queue(), ^{
		NSMutableString *s = [NSMutableString string];
		for (GCController *c in GCController.controllers) {
			[s appendFormat:@"%@ (%@)%s%s%s\n", c.vendorName, c.productCategory, c.extendedGamepad ? ", gamepad" : "",
			    c.microGamepad ? ", remote" : "", c.motion ? ", motion" : ""];
			if (c.battery) {
				[s appendFormat:@"  battery %.0f%%\n", c.battery.batteryLevel * 100];
			}
			if (c.motion) {
				GCMotion *m = c.motion;
				[s appendFormat:@"  gravity %+.2f %+.2f %+.2f  moves %+.2f %+.2f %+.2f\n", m.gravity.x, m.gravity.y, m.gravity.z,
				    m.userAcceleration.x, m.userAcceleration.y, m.userAcceleration.z];
			}
			NSArray *names = [c.physicalInputProfile.elements.allKeys sortedArrayUsingSelector:@selector(compare:)];
			for (NSString *n in names) {
				GCControllerElement *e = c.physicalInputProfile.elements[n];
				if ([e isKindOfClass:GCControllerButtonInput.class] && ((GCControllerButtonInput *)e).value > 0) {
					[s appendFormat:@"  %@ %.2f\n", n, ((GCControllerButtonInput *)e).value];
				}
			}
		}
		if (s.length == 0) {
			[s appendString:@"No game controller or Siri Remote.\n"];
		}
		[s appendFormat:@"\nKeyboard   %@", GCKeyboard.coalescedKeyboard ? GCKeyboard.coalescedKeyboard.vendorName ?: @"yes" : @"none"];
		r = s;
	});
	return r;
}

static DebugPage *
page(NSString *title, NSString *(*text)(void), NSString *hint, void (^select)(UIViewController *))
{
	DebugPage *p = [DebugPage new];
	p.title = title;
	p.text = ^{ return text(); };
	p.hint = hint;
	p.select = select;
	return p;
}

NSArray<DebugPage *> *
debug_pages(void)
{
	return @[
		page(@"System", system_text, nil, nil),
		page(@"Sensors", sensors_text, @"Select: load every processor, or stop", ^(UIViewController *v) { (void)v; stress(); }),
		page(@"CPU & Memory", cpu_text, @"Select: load every processor, or stop", ^(UIViewController *v) { (void)v; stress(); }),
		page(@"Network", network_text, @"Select: test DNS, HTTPS and the download speed", ^(UIViewController *v) { (void)v; net_test(); }),
		page(@"Sound", sound_text, @"Select: play a tone", ^(UIViewController *v) { (void)v; sound_test(); }),
		page(@"Video & Web", video_text, @"Select: decode the test films", ^(UIViewController *v) { (void)v; video_test(); }),
		page(@"Films", films_text, @"Select: play the test films on the screen", ^(UIViewController *v) { films_play(v); }),
		page(@"Controllers", controllers_text, nil, nil),
	];
}
